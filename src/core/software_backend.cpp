// SPDX-License-Identifier: GPL-3.0-or-later
// The software backend: sound made on the device's own processor (SPEC-025, SPEC-070).
//
// An emulated SID chip takes a varying time to make its samples, and a sound device wants them at a steady
// rate. So the two are kept apart by a ring buffer: the render thread keeps it full, and the audio thread
// empties it. The buffer is short, a sixth of a second, because everything the user does to the sound is heard
// only after what is already in it.
//
// Four threads take part, and the locks follow from who may wait for whom (SPEC-022):
//
//   the UI thread and the quick worker   call the operations; load() comes from the worker
//   the render thread                    calls render_step(), and shares the state with them under mutex_
//   the audio thread                     calls pull(), and may not wait: it sees the ring and atomics only
//
// Giving a tune to the engine and opening a device can both take long, so neither is done under mutex_. The
// engine is protected by loading_ meanwhile, and the device by a lock of its own, sink_mutex_, which is always
// taken before mutex_.
//
// It is told in three chapters: the operations the player calls, and going away safely; the way of a sample,
// rendered, kept in the ring and played; and the sound device, opened, lost, and opened again.
#include "spz/software_backend.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace spz {

// ==================================================================================================================
// Chapter one: the operations
// ==================================================================================================================

// ---- Loading a tune ----------------------------------------------------------------------------------------------

// The slow part, the engine and then the device, is done with the lock let go, and a stop() or another load() may
// come in that time. Each of them takes a new ticket, so this load sees at the end that it was overtaken, and
// leaves everything as the later one has made it.
bool SoftwareBackend::load(const std::vector<std::uint8_t>& tune, int subtune, const EngineSettings& settings,
                           std::string* why) {
    const auto refuse = [why](const std::string& reason) {
        if (why) *why = reason;
        return false;
    };
    const std::uint64_t ticket = begin_load();
    std::string reason;
    const bool engine_ok = engine_->load(tune, subtune, settings, &reason);
    const bool stream_ok = !engine_ok || ready_stream(ticket, settings.sample_rate);

    std::lock_guard<std::mutex> lock(mutex_);
    loading_ = false;   // loads come one at a time, from the player's worker
    if (ticket != ticket_) return refuse("MSG_ENGINE_REFUSED");
    if (!engine_ok) return refuse(reason.empty() ? "MSG_ENGINE_REFUSED" : reason);
    rate_ = settings.sample_rate;   // also without a device: resume() opens one at this rate
    if (!stream_ok) return refuse("MSG_NO_SOUND");
    take_loaded_tune();
    return true;
}

// From here until loading_ is taken back, nothing but the load touches the engine.
std::uint64_t SoftwareBackend::begin_load() {
    std::lock_guard<std::mutex> lock(mutex_);
    quiet_callback();
    loaded_ = false;
    started_ = false;
    paused_ = false;
    loading_ = true;
    clear_buffer();
    return ++ticket_;
}

void SoftwareBackend::take_loaded_tune() {
    loaded_ = true;
    length_ = 0;
    rendered_ = 0;
    end_told_ = false;
    chips_ = engine_->chips();
    // A new subtune starts with everything on; the player says again what it wants off.
    for (int chip = 0; chip < 3; ++chip) {
        filter_on_[chip] = true;
        for (int voice = 0; voice < 3; ++voice) muted_[chip][voice] = false;
    }
    controls_changed_ = true;
    const std::size_t chunk = std::max<std::size_t>(1, static_cast<std::size_t>(rate_) * kChunkMs / 1000);
    chunk_.assign(2 * chunk, 0);
}

// ---- Starting, pausing and stopping ------------------------------------------------------------------------------

void SoftwareBackend::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = true;
    paused_ = false;
    update_active();
}

void SoftwareBackend::pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    paused_ = true;
    quiet_callback();
}

void SoftwareBackend::resume() {
    unsigned rate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        paused_ = false;
        const bool has_device = open_ && !gone_;
        if (!loaded_ || has_device || reopening_ || resuming_) {
            update_active();
            return;
        }
        resuming_ = true;
        rate = rate_;
    }
    // The device has gone (SPEC-078): Play/Pause tries it again, on the worker (SPEC-022). Without a worker that
    // happens here and now, so the lock is let go first.
    on_worker([this, rate] { open_to_resume(rate); });
}

void SoftwareBackend::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++ticket_;
    quiet_callback();
    loaded_ = false;
    started_ = false;
    paused_ = false;
    length_ = 0;
    rendered_ = 0;
    clear_buffer();
}

// ---- Muting, skipping and looking at the chips -------------------------------------------------------------------

// The engine belongs to the render thread while a tune plays. What is asked for here is only written down, and
// the next turn of the render loop gives it to the engine.

void SoftwareBackend::set_muted(int chip, int voice, bool muted) {
    if (chip < 0 || chip > 2 || voice < 0 || voice > 2) return;
    std::lock_guard<std::mutex> lock(mutex_);
    muted_[chip][voice] = muted;
    controls_changed_ = true;
}

void SoftwareBackend::set_filter(int chip, bool on) {
    if (chip < 0 || chip > 2) return;
    std::lock_guard<std::mutex> lock(mutex_);
    filter_on_[chip] = on;
    controls_changed_ = true;
}

void SoftwareBackend::set_skip(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (skip_ && !on) skip_off_ms_ = clock_->now_ms();
    skip_ = on;
    counting_.store(false);
}

bool SoftwareBackend::registers(int chip, std::uint8_t out[Engine::kRegisters]) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_ || chip < 0 || chip >= chips_) return false;
    return engine_->registers(chip, out);
}

int SoftwareBackend::chips() const {
    std::lock_guard<std::mutex> lock(mutex_);
    // While a load gives the engine its tune, the engine is not asked.
    return loaded_ || loading_ ? chips_ : engine_->chips();
}

BackendAbilities SoftwareBackend::can() const { return BackendAbilities{true, true, true, true}; }

// ---- Going away while others still run ---------------------------------------------------------------------------

// Timers, jobs on other threads and the sink's report of a lost device can all come after the backend has begun
// to go. Each is wrapped by guarded(), which lets it run only while the backend lives, and the destructor waits
// for those that have begun. A Life is shared by them all, so it is there to be asked even when the backend is not.

struct SoftwareBackend::Life {
    std::mutex mutex;
    std::condition_variable idle;
    bool alive = true;
    int running = 0;   // guarded jobs that run now
};

namespace {

// Holds a backend's Life for one guarded job: `entered` is false if the backend has begun to go.
struct LifeEntry {
    template <typename LifeT>
    explicit LifeEntry(const std::shared_ptr<LifeT>& life) {
        std::lock_guard<std::mutex> lock(life->mutex);
        if (!life->alive) return;
        ++life->running;
        leave = [life] {
            std::lock_guard<std::mutex> held(life->mutex);
            if (--life->running == 0) life->idle.notify_all();
        };
    }
    ~LifeEntry() {
        if (leave) leave();
    }
    LifeEntry(const LifeEntry&) = delete;
    LifeEntry& operator=(const LifeEntry&) = delete;
    bool entered() const { return static_cast<bool>(leave); }
    std::function<void()> leave;
};

}  // namespace

SoftwareBackend::SoftwareBackend(Engine* engine, AudioSink* sink, Clock* clock, Executor* ui, Executor* worker)
    : engine_(engine), sink_(sink), clock_(clock), ui_(ui), worker_(worker), life_(std::make_shared<Life>()),
      ring_(2 * kRingFrames, 0) {
    // The device can be lost on any thread: the callback only says so, and the rest is done on the UI thread.
    sink_->on_device_lost(guarded([this] {
        lost_.store(true);
        active_.store(false);
        ui_->post(guarded([this] { device_was_lost(); }));
    }));
}

SoftwareBackend::~SoftwareBackend() {
    // The sink no longer calls back; then whatever of ours still runs on another thread is waited for, and
    // nothing of ours runs after this.
    sink_->on_device_lost(nullptr);
    {
        std::unique_lock<std::mutex> lock(life_->mutex);
        life_->alive = false;
        life_->idle.wait(lock, [this] { return life_->running == 0; });
    }
    if (reopen_timer_ != 0) clock_->cancel(reopen_timer_);
    quiet_callback();
    std::lock_guard<std::mutex> sink_lock(sink_mutex_);
    if (open_) sink_->close();
}

std::function<void()> SoftwareBackend::guarded(std::function<void()> fn) {
    std::shared_ptr<Life> life = life_;
    return [life, fn] {
        const LifeEntry entry(life);
        if (entry.entered()) fn();
    };
}

void SoftwareBackend::on_worker(std::function<void()> fn) {
    if (worker_) worker_->post(guarded(std::move(fn)));
    else fn();
}

void SoftwareBackend::set_listener(SoundBackendListener* listener) { listener_ = listener; }

void SoftwareBackend::post(void (SoundBackendListener::*event)()) {
    ui_->post(guarded([this, event] {
        if (listener_) (listener_->*event)();
    }));
}

// ==================================================================================================================
// Chapter two: the way of a sample, from the engine to the device (SPEC-070, SPEC-066, SPEC-064)
// ==================================================================================================================
//
// The ring is a queue with one writer and one reader. written_ and read_ count frames for as long as a subtune
// lasts and never wrap; a frame's place in the ring is its number modulo the ring's size. The writer alone moves
// written_ and the reader alone moves read_, so neither needs a lock, and what lies between the two is what is
// buffered.
//
// Two operations break that rule, because they throw buffered frames away: clearing the buffer, and moving the
// end of the subtune to before what has been rendered. Both first call quiet_callback(), after which the reader
// touches nothing until update_active() lets it play again.
//
// All counts are in stereo frames, and a frame is two samples of 16 bits.

namespace {

// Calls copy(place in the ring, frames done before, frames now) for each unbroken run of `frames` frames from
// number `first` on: one run, or two where they go round the end of the ring.
template <typename Copy>
void for_each_run(std::uint64_t first, std::size_t frames, std::size_t ring_frames, Copy copy) {
    std::size_t at = static_cast<std::size_t>(first % ring_frames);
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t run = std::min(frames - done, ring_frames - at);
        copy(at, done, run);
        done += run;
        at = (at + run) % ring_frames;
    }
}

constexpr std::size_t bytes_of(std::size_t frames) { return frames * 2 * sizeof(std::int16_t); }

}  // namespace

// ---- Rendering: from the engine into the ring --------------------------------------------------------------------

bool SoftwareBackend::render_step() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_ || loading_ || lost_.load()) return false;
    apply_controls();
    // Underruns are not counted while skipping, nor for a second after (SPEC-066).
    counting_.store(!skip_ && (skip_off_ms_ < 0 || clock_->now_ms() - skip_off_ms_ >= kQuietAfterSkipMs));

    if (all_rendered_.load()) {
        tell_end_once_played();
        return false;
    }
    const std::size_t room = kRingFrames - buffered();
    const std::size_t chunk = chunk_.size() / 2;
    if (room == 0 || chunk == 0) return false;
    if (skip_) pass_over(chunk);
    const std::size_t got = render_into_ring(std::min(chunk, room));
    if (length_ > 0 && rendered_ >= length_) {
        end_at_.store(written_.load());
        all_rendered_.store(true);
    }
    return got > 0;
}

// Skipping (SPEC-066): the engine has to make every sample of a tune to get to a later one, so a tune is hurried
// by rendering kSkipTimes chunks for every one that is played. These are the others.
void SoftwareBackend::pass_over(std::size_t chunk) {
    for (int i = 0; i + 1 < kSkipTimes; ++i) {
        const std::size_t asked = static_cast<std::size_t>(std::min<std::uint64_t>(chunk, left_to_render()));
        if (asked == 0) break;
        const std::size_t got = engine_->render(chunk_.data(), asked);
        if (got == 0) break;
        rendered_ += got;
        skipped_.fetch_add(got);
    }
}

std::size_t SoftwareBackend::render_into_ring(std::size_t most) {
    const std::size_t asked = static_cast<std::size_t>(std::min<std::uint64_t>(most, left_to_render()));
    if (asked == 0) return 0;
    const std::size_t got = std::min(engine_->render(chunk_.data(), asked), asked);
    if (got == 0) return 0;
    const std::uint64_t written = written_.load();
    for_each_run(written, got, kRingFrames, [this](std::size_t at, std::size_t done, std::size_t run) {
        std::memcpy(ring_.data() + 2 * at, chunk_.data() + 2 * done, bytes_of(run));
    });
    rendered_ += got;
    // Only now may the reader see them: the release goes with the acquire in play_from_ring().
    written_.store(written + got, std::memory_order_release);
    return got;
}

std::uint64_t SoftwareBackend::left_to_render() const {
    if (length_ == 0) return UINT64_MAX;
    return length_ > rendered_ ? length_ - rendered_ : 0;
}

void SoftwareBackend::apply_controls() {
    if (!controls_changed_) return;
    controls_changed_ = false;
    for (int chip = 0; chip < chips_ && chip < 3; ++chip) {
        for (int voice = 0; voice < 3; ++voice) engine_->set_muted(chip, voice, muted_[chip][voice]);
        engine_->set_filter(chip, filter_on_[chip]);
    }
}

// ---- Playing: from the ring to the device ------------------------------------------------------------------------

// The audio callback (SPEC-022). busy_ is what quiet_callback() waits for, so it is set before active_ is read:
// either this sees that it must be quiet, or the other sees that it has to wait.
void SoftwareBackend::pull(std::int16_t* out, std::size_t frames) {
    busy_.store(true);
    if (!active_.load() || !play_from_ring(out, frames)) std::memset(out, 0, bytes_of(frames));
    busy_.store(false);
}

// False if the subtune's output has not started yet: it waits for a stock of frames, so that it does not falter
// at once. A subtune shorter than that stock starts when all of it is there.
bool SoftwareBackend::play_from_ring(std::int16_t* out, std::size_t frames) {
    const std::uint64_t written = written_.load(std::memory_order_acquire);
    const std::uint64_t read = read_.load(std::memory_order_relaxed);
    const std::uint64_t buffered = written - read;
    if (!output_started_.load()) {
        const bool enough = buffered >= kStartFrames || (all_rendered_.load() && buffered > 0);
        if (!enough) return false;
        output_started_.store(true);
    }
    const std::size_t taken = static_cast<std::size_t>(std::min<std::uint64_t>(frames, buffered));
    for_each_run(read, taken, kRingFrames, [this, out](std::size_t at, std::size_t done, std::size_t run) {
        std::memcpy(out + 2 * done, ring_.data() + 2 * at, bytes_of(run));
    });
    read_.store(read + taken, std::memory_order_release);
    played_.fetch_add(taken);
    if (taken < frames) {
        std::memset(out + 2 * taken, 0, bytes_of(frames - taken));
        const bool past_the_end = all_rendered_.load() && read + taken >= end_at_.load();
        if (counting_.load() && !past_the_end) underruns_.fetch_add(frames - taken);
    }
    return true;
}

void SoftwareBackend::quiet_callback() {
    active_.store(false);
    while (busy_.load()) std::this_thread::yield();
}

void SoftwareBackend::update_active() {
    active_.store(loaded_ && started_ && !paused_ && open_ && !lost_.load());
}

// ---- The end of the subtune --------------------------------------------------------------------------------------

// A song has ended when its last sample has been played, not when it has been rendered (SPEC-064). The callback
// cannot tell anybody, since posting a job takes a lock, so the render loop looks.
void SoftwareBackend::tell_end_once_played() {
    if (end_told_ || read_.load() < end_at_.load()) return;
    end_told_ = true;
    post(&SoundBackendListener::song_ended);
}

void SoftwareBackend::set_length(std::uint64_t samples) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool was_active = active_.load();
    quiet_callback();
    length_ = samples;
    end_told_ = false;
    all_rendered_.store(false);
    if (samples > 0 && rendered_ >= samples) {
        // Rendered past the end already: what lies past it in the buffer is taken back.
        const std::uint64_t excess = rendered_ - samples;
        const std::uint64_t written = written_.load();
        const std::uint64_t unread = written - read_.load();
        const std::uint64_t back = std::min(excess, unread);
        written_.store(written - back);
        rendered_ = samples;
        end_at_.store(written - back);
        all_rendered_.store(true);
    }
    if (was_active) update_active();
}

void SoftwareBackend::clear_buffer() {
    written_.store(0);
    read_.store(0);
    played_.store(0);
    skipped_.store(0);
    output_started_.store(false);
    all_rendered_.store(false);
    end_at_.store(0);
}

// ---- What the counters say ---------------------------------------------------------------------------------------

std::uint64_t SoftwareBackend::position() const { return played_.load() + skipped_.load(); }

std::uint64_t SoftwareBackend::underruns() const { return underruns_.load(); }

std::size_t SoftwareBackend::buffered() const {
    return static_cast<std::size_t>(written_.load() - read_.load());
}

// ==================================================================================================================
// Chapter three: the sound device (SPEC-073, SPEC-078)
// ==================================================================================================================
//
// A stream is opened by the first tune and left open: the device then gets silence between tunes, and the next
// tune at the same rate starts without waiting for it. It is opened anew only for another rate, or when the
// device was lost.
//
// A device goes away when headphones are pulled out or the sound server stops. That is not the end of the tune:
// rendering waits, the stream is closed and tried again a few times, and what was in the ring is still there to
// carry on with. Only when all the attempts have failed is the player told that the device is gone. Then
// Play/Pause is the user's way to try once more.
//
// Opening and closing are done with sink_mutex_ held and mutex_ not, so that the other operations never wait for
// a device. While that goes on, a load may come to need a stream too. Whoever gets sink_mutex_ later therefore
// looks again whether there is still anything to do.

// ---- Having a stream ---------------------------------------------------------------------------------------------

// For the load with this ticket: true if there is a stream at `rate`, or if the load has been overtaken and it no
// longer matters.
bool SoftwareBackend::ready_stream(std::uint64_t ticket, unsigned rate) {
    std::lock_guard<std::mutex> sink_lock(sink_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool good = open_ && open_rate_ == rate && !gone_;
        if (good || ticket != ticket_) return true;
    }
    return open_stream(rate);
}

// The old stream is given up and the attempts below are called off in one go under the lock. In between, a report
// of the old stream's loss would start the attempts again, and they would close the new one.
bool SoftwareBackend::open_stream(unsigned rate) {
    bool was_open;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was_open = give_up_stream();
        if (reopen_timer_ != 0) {
            clock_->cancel(reopen_timer_);
            reopen_timer_ = 0;
        }
        reopening_ = false;
    }
    if (was_open) sink_->close();
    if (!open_sink(rate)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    note_stream_open(rate);
    return true;
}

void SoftwareBackend::close_stream() {
    bool was_open;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was_open = give_up_stream();
    }
    if (was_open) sink_->close();
}

bool SoftwareBackend::give_up_stream() {
    quiet_callback();
    const bool was_open = open_;
    open_ = false;
    return was_open;
}

bool SoftwareBackend::open_sink(unsigned rate) {
    return sink_->open(rate, [this](std::int16_t* out, std::size_t frames) { pull(out, frames); });
}

void SoftwareBackend::note_stream_open(unsigned rate) {
    open_ = true;
    open_rate_ = rate;
    gone_ = false;
    lost_.store(false);
}

// ---- Losing the device, and trying it again ----------------------------------------------------------------------

// On the UI thread, after the sink's report; that itself only stops the callback and the rendering.
void SoftwareBackend::device_was_lost() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (reopening_ || !open_) return;
        reopening_ = true;   // from here on nothing else opens or closes the stream on this account
        post(&SoundBackendListener::device_lost);
    }
    {
        // A load may have opened a new stream meanwhile (open_stream() ends reopening_): that one stays.
        std::lock_guard<std::mutex> sink_lock(sink_mutex_);
        bool still;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            still = reopening_;
        }
        if (still) close_stream();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!reopening_) return;
    lost_.store(true);
    tries_ = 0;
    reopen_timer_ = clock_->call_after(kReopenEveryMs, guarded([this] { try_reopen(); }));
}

void SoftwareBackend::try_reopen() {
    unsigned rate;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        reopen_timer_ = 0;
        if (!reopening_) return;
        ++tries_;
        rate = rate_;
    }
    // The device is opened on the worker (SPEC-022); what came of it is told on the UI thread.
    on_worker([this, rate] {
        if (reopen_once(rate)) return;
        if (worker_) ui_->post(guarded([this] { reopen_failed(); }));
        else reopen_failed();
    });
}

// True if there is a stream now, by this attempt or by a load that opened one meanwhile.
bool SoftwareBackend::reopen_once(unsigned rate) {
    std::lock_guard<std::mutex> sink_lock(sink_mutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (open_) return true;
    }
    if (!open_sink(rate)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    note_stream_open(rate);
    reopening_ = false;
    update_active();
    post(&SoundBackendListener::device_back);
    return true;
}

void SoftwareBackend::reopen_failed() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!reopening_) return;
    if (tries_ < kReopenTries) {
        reopen_timer_ = clock_->call_after(kReopenEveryMs, guarded([this] { try_reopen(); }));
        return;
    }
    // It did not come back: the player pauses, and Play/Pause tries again (resume()).
    reopening_ = false;
    gone_ = true;
    lost_.store(true);
    post(&SoundBackendListener::device_gone);
}

// ---- Trying once more when the user asks -------------------------------------------------------------------------

void SoftwareBackend::open_to_resume(unsigned rate) {
    std::lock_guard<std::mutex> sink_lock(sink_mutex_);
    bool needed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        needed = gone_ || !open_;
    }
    const bool opened = !needed || open_stream(rate);
    std::lock_guard<std::mutex> lock(mutex_);
    resuming_ = false;
    if (!opened) {
        lost_.store(true);
        gone_ = true;
        ui_->post(guarded([this] {
            if (listener_) listener_->failed("MSG_NO_SOUND");
        }));
    }
    update_active();
}

}  // namespace spz
