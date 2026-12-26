// SPDX-License-Identifier: GPL-3.0-or-later
// The player: what plays now, and what plays next (SPEC-060 to SPEC-069).
//
// The player is one state machine on the UI thread. It always has at most one current entry, and that entry
// is in one of SPEC-060's states. Three things move it on: a key, an answer it was waiting for (a file read,
// a tune fetched, a timer), and the backend, when a song ends or the sound fails.
//
// The answers are the difficulty. Reading a tune and fetching one both take long enough for the user to press
// another key first, and then the answer is about an entry nobody wants any more. So every piece of work
// carries the number of the generation it was started in, and new_generation() is called whenever the player
// moves on. An answer from an older generation is dropped where it arrives. Nothing has to be found and
// cancelled for the state to be right; cancelling only saves work.
//
// The other idea that runs through the code is `reach_`: how the current entry was reached. A user who
// pressed Enter on a tune wants that tune, and is told why it does not play. Someone stepping through a list
// wants the one they stop at. When the app plays by itself nobody is looking, so it goes on to something that
// does play. The same absent file therefore leads to three different things.
//
// The player is told in four files, in the order an entry meets them:
//
//   player.cpp        this one: the keys, moving on by itself, and what the player reports
//   player_load.cpp   from a path to sound: reading the file, checking it, choosing its engine
//   player_fetch.cpp  a tune that is not on the device, and fetching the next one ahead of time
//   player_sound.cpp  voices and filters, and what happens when the engine cannot keep up
#include "spz/player.h"

#include <map>
#include <mutex>

namespace spz {

// ---- Making a player, and taking over the backend ----------------------------------------------------------------

namespace {

std::uint64_t seed_of(const PlayerOptions& options, const Clock* clock) {
    if (options.has_seed) return options.seed;
    return clock ? static_cast<std::uint64_t>(clock->wall_time_s()) : 0;
}

// The player that drives each backend now: the last one made on it, which is also its listener. A player
// made on a backend another drove (a new collection root, SPEC-040) takes it over; only the one that
// drives it may take back what a late load of its own gave the backend.
std::mutex g_drivers_mutex;
std::map<const SoundBackend*, const Player*>& drivers() {
    static std::map<const SoundBackend*, const Player*> map;
    return map;
}

}  // namespace

Player::Player(const PlayerSeams& seams, const PlayerOptions& options, const Settings* settings)
    : seams_(seams), options_(options), settings_(settings),
      generation_shared_(std::make_shared<std::atomic<std::uint64_t>>(0)),
      generator_(seed_of(options, seams.clock)) {
    if (seams_.backend) {
        {
            std::lock_guard<std::mutex> lock(g_drivers_mutex);
            drivers()[seams_.backend] = this;
        }
        seams_.backend->set_listener(this);
    }
}

Player::~Player() {
    if (seams_.backend) {
        std::lock_guard<std::mutex> lock(g_drivers_mutex);
        const auto found = drivers().find(seams_.backend);
        if (found != drivers().end() && found->second == this) drivers().erase(found);
    }
    lifetime_.end();
    for (Clock::TimerId* id : {&wait_timer_, &failed_timer_, &ahead_timer_, &tick_timer_}) cancel_timer(id);
}

bool Player::drives_backend() const {
    std::lock_guard<std::mutex> lock(g_drivers_mutex);
    const auto found = drivers().find(seams_.backend);
    return found != drivers().end() && found->second == this;
}

void Player::set_listing(const Listing* listing) { listing_ = listing; }
void Player::set_speed_factors(const SpeedFactors& factors) { factors_ = factors; }
void Player::set_roms(const Roms& roms) { roms_ = roms; }
void Player::set_playing_off(bool off) { playing_off_ = off; }

// ---- The settings, as far as their parts are built (SPEC-115) ----------------------------------------------------

void Player::settings_changed() {
#if SPZ_PART_SHUFFLE
    if (!queue_.empty() && settings_ && settings_->shuffle != queue_.shuffled()) queue_.set_shuffle(settings_->shuffle);
#endif
    notify();
}

bool Player::shuffle_on() const {
#if SPZ_PART_SHUFFLE
    return settings_ && settings_->shuffle;
#else
    return false;
#endif
}

bool Player::repeat_all() const {
#if SPZ_PART_MODES
    return settings_ && settings_->repeat_all;
#else
    return false;
#endif
}

WhenSongEnds Player::when_song_ends() const {
#if SPZ_PART_MODES
    return settings_ ? settings_->when_song_ends : WhenSongEnds::Subtunes;
#else
    return WhenSongEnds::Subtunes;
#endif
}

// ---- Generations, and the timers that belong to them -------------------------------------------------------------

void Player::new_generation() {
    ++generation_;
    generation_shared_->store(generation_);
    for (Clock::TimerId* id : {&wait_timer_, &failed_timer_, &ahead_timer_, &tick_timer_}) cancel_timer(id);
}

Clock::TimerId Player::timer(Millis ms, void (Player::*fn)()) {
    if (!seams_.clock) return 0;
    const Lifetime::Token alive = lifetime_.token();
    const std::uint64_t generation = generation_;
    return seams_.clock->call_after(ms < 0 ? 0 : ms, [this, alive, generation, fn] {
        if (alive.alive() && generation == generation_) (this->*fn)();
    });
}

void Player::cancel_timer(Clock::TimerId* id) {
    if (*id != 0 && seams_.clock) seams_.clock->cancel(*id);
    *id = 0;
}

// ---- The keys that choose a tune ---------------------------------------------------------------------------------

void Player::play(const std::vector<Entry>& queue, std::size_t chosen) {
    if (queue.empty() || chosen >= queue.size()) return;
    if (refuse_while_off()) return;
    unload();
    queue_.set(queue, chosen, shuffle_on());
    go_to_entry(Reach::Key, 0);
}

void Player::next_tune() {
    if (queue_.empty() || !has_entry_) return;
    if (refuse_while_off()) return;
    if (!queue_.next(repeat_all())) {           // at the last entry: playback stops
        stop();
        return;
    }
    unload();
    go_to_entry(Reach::Step, 0);
}

void Player::previous_tune() {
    if (queue_.empty() || !has_entry_) return;
    if (refuse_while_off()) return;
    queue_.previous();
    unload();
    go_to_entry(Reach::Step, 0);
}

// Subtunes come before tunes: stepping past the last or the first one steps to another tune (SPEC-061).
void Player::next_subtune() {
    if (queue_.empty() || !has_entry_) return;
    const int at = subtune_stepped_from();
    if (!tune_known_ || at < 1 || at >= subtunes_) {
        next_tune();
        return;
    }
    step_to_subtune(at + 1);
}

void Player::previous_subtune() {
    if (queue_.empty() || !has_entry_) return;
    const int at = subtune_stepped_from();
    if (!tune_known_ || at <= 1) {
        previous_tune();
        return;
    }
    step_to_subtune(at - 1);
}

// While a subtune loads, a second press counts from the one on its way, so that quick presses add up.
int Player::subtune_stepped_from() const {
    return state_ == PlayerState::Loading && want_subtune_ > 0 ? want_subtune_ : subtune_;
}

void Player::step_to_subtune(int subtune) {
    if (refuse_while_off()) return;
    unload();
    reach_ = Reach::Step;
    bad_files_ = 0;
    load_current(subtune);
}

// The queue's current entry becomes the player's. What was chosen for a tune (its voices, its engine) holds
// while the entries are of that tune, so going to another subtune of it in a playlist changes nothing.
void Player::go_to_entry(Reach reach, int subtune) {
    entry_ = queue_.current();
    has_entry_ = true;
    reach_ = reach;
    just_fetched_ = false;
    if (entry_.path != loaded_path_) forget_tune();
    if (reach != Reach::Unattended) forget_failures();
    load_current(subtune);
}

void Player::forget_tune() {
    loaded_path_ = entry_.path;
    reset_tune_choices();
    tune_known_ = false;
    subtune_ = 0;
    subtunes_ = 0;
    length_ms_ = 0;
}

// Unpacking the whole collection needs the memory and the card to itself, so nothing is loaded meanwhile.
bool Player::refuse_while_off() {
    if (!playing_off_) return false;
    notice("MSG_UNPACKING");
    return true;
}

// ---- The keys that act on the current tune -----------------------------------------------------------------------

void Player::play_pause() {
    switch (state_) {
        case PlayerState::Idle:
        case PlayerState::Failed:
            if (!has_entry_ || queue_.empty()) return;
            if (refuse_while_off()) return;
            reach_ = Reach::Key;
            forget_failures();
            just_fetched_ = false;
            load_current(subtune_played_last());
            break;
        case PlayerState::Playing:
            seams_.backend->pause();
            state_ = PlayerState::Paused;
            paused();
            notify();
            break;
        case PlayerState::Paused:
            seams_.backend->resume();
            state_ = PlayerState::Playing;
            started(false);
            notify();
            break;
        default:
            break;
    }
}

int Player::subtune_played_last() const { return tune_known_ && subtune_ > 0 ? subtune_ : 0; }

void Player::restart() {
#if SPZ_PART_RESTART
    if (!has_entry_ || queue_.empty()) return;
    switch (state_) {
        case PlayerState::Idle:
        case PlayerState::Failed:
        case PlayerState::Playing:
        case PlayerState::Paused:
            if (refuse_while_off()) return;
            unload();
            reach_ = Reach::Key;
            bad_files_ = 0;
            just_fetched_ = false;
            load_current(subtune_played_last());
            break;
        default:
            break;
    }
#endif
}

// The entry stays current after a stop, so that Play/Pause can take it up again.
void Player::stop() {
    if (!has_entry_ || state_ == PlayerState::Idle) return;
    go_idle("");
}

void Player::unload() {
    if (loaded() && seams_.backend) seams_.backend->stop();
    skipping_ = false;
}

void Player::go_idle(const std::string& notice_id) {
    unload();
    give_up_fetches();
    new_generation();
    state_ = PlayerState::Idle;
    message_.clear();
    if (!notice_id.empty()) notice(notice_id);
    notify();
}

// ---- What is remembered between runs (SPEC-131) ------------------------------------------------------------------

void Player::restore(const std::vector<Entry>& queue, std::size_t place) {
    if (queue.empty()) return;
    if (place >= queue.size()) place = 0;
    unload();
    give_up_fetches();
    new_generation();
    queue_.set(queue, place, false);
    if (shuffle_on()) queue_.set_shuffle(true);
    entry_ = queue_.current();
    has_entry_ = true;
    state_ = PlayerState::Idle;
    message_.clear();
    forget_tune();
    notify();
}

// ---- What follows a song -----------------------------------------------------------------------------------------

void Player::song_ended() {
    if (state_ != PlayerState::Playing) return;
    if (playing_off_) {
        go_idle("MSG_UNPACKING");
        return;
    }
    switch (when_song_ends()) {
        case WhenSongEnds::Repeat:
            reach_ = Reach::Unattended;
            load_current(subtune_);
            return;
        case WhenSongEnds::Stop:
            go_idle("");
            return;
        default:
            break;
    }
    if (next_is_subtune()) {
        reach_ = Reach::Unattended;
        load_current(subtune_ + 1);
        return;
    }
    present_only_ = false;
    passed_ = 0;
    next_unattended();
}

bool Player::next_is_subtune() const {
    return when_song_ends() == WhenSongEnds::Subtunes && entry_subtune() == 0 && tune_known_ && subtune_ >= 1 &&
           subtune_ < subtunes_;
}

int Player::entry_subtune() const {
    return entry_.subtune >= 1 && (!tune_known_ || entry_.subtune <= subtunes_) ? entry_.subtune : 0;
}

void Player::next_unattended() {
    if (playing_off_) {
        go_idle("MSG_UNPACKING");
        return;
    }
    if (!queue_.next(repeat_all())) {
        go_idle(present_only_ ? "MSG_REST_ABSENT" : "");
        return;
    }
    go_to_entry(Reach::Unattended, 0);
}

// An entry that cannot play now is passed over without a word. The count is what ends it: a queue in which
// nothing can play would otherwise be gone round for ever.
void Player::pass_over() {
    ++passed_;
    if (passed_ > queue_.size()) {      // round the whole queue once, and nothing to play
        go_idle(present_only_ ? "MSG_REST_ABSENT" : "");
        return;
    }
    next_unattended();
}

// ---- Failing -----------------------------------------------------------------------------------------------------

// A failure stays on the screen until a key is pressed, unless the app was playing by itself. Then it stays
// for kFailedWaitMs and the next entry is tried. What is tried depends on the kind of failure: bad files are
// counted, because many in a row mean that something is wrong with the collection, not with a tune; after a
// failure of the network only entries on the device are tried (SPEC-143).
namespace {

bool is_bad_file(const std::string& message) {
    return message == "MSG_INVALID_SID" || message == "MSG_ENGINE_REFUSED" || message == "MSG_NEEDS_BASIC" ||
           message == "MSG_FETCH_NOT_FOUND" || message == "MSG_FETCH_MISMATCH";
}

bool is_network_failure(const std::string& message) {
    return message == "MSG_FETCH_NETWORK" || message == "MSG_FETCH_TOO_LARGE" || message == "MSG_CARD_FULL" ||
           message == "MSG_CANNOT_WRITE";
}

}  // namespace

void Player::fail(const std::string& message) {
    state_ = PlayerState::Failed;
    message_ = message;
    if (is_bad_file(message)) ++bad_files_;
    failed_for_network_ = is_network_failure(message);
    cancel_timer(&failed_timer_);
    if (reach_ == Reach::Unattended && message != "MSG_NO_SOUND" && message != "MSG_ENTRY_MISSING") {
        failed_timer_ = timer(kFailedWaitMs, &Player::unattended_wait_over);
    }
    notify();
}

void Player::unattended_wait_over() {
    failed_timer_ = 0;
    if (state_ != PlayerState::Failed) return;
    if (bad_files_ >= kBadFilesInARow) {
        go_idle("MSG_STOPPED_BAD_FILES");
        return;
    }
    present_only_ = failed_for_network_;
    passed_ = 0;
    next_unattended();
}

void Player::forget_failures() {
    bad_files_ = 0;
    present_only_ = false;
    passed_ = 0;
    notice_needed_said_ = false;
}

// ---- The sound output's events (SPEC-025) ------------------------------------------------------------------------

// The backend tries to get its output back by itself. The player acts only when it has given up.
void Player::device_lost() {}
void Player::device_back() {}

void Player::device_gone() {
    if (state_ != PlayerState::Playing) return;
    seams_.backend->pause();
    state_ = PlayerState::Paused;
    paused();
    notice("MSG_NO_SOUND");
    notify();
}

void Player::failed(const std::string& reason) {
    if (state_ != PlayerState::Loading && !loaded()) return;
    new_generation();
    skipping_ = false;
    fail(reason.empty() ? "MSG_ENGINE_REFUSED" : reason);
}

// ---- What it reports ---------------------------------------------------------------------------------------------

void Player::notify() {
    if (seams_.listener) seams_.listener->changed();
}

void Player::notice(const std::string& id) {
    if (seams_.listener) seams_.listener->notice(id, {});
}

bool Player::loaded() const { return state_ == PlayerState::Playing || state_ == PlayerState::Paused; }

PlayerStatus Player::status() const {
    PlayerStatus out;
    out.state = state_;
    out.has_entry = has_entry_;
    out.entry = entry_;
    out.message = state_ == PlayerState::Failed ? message_ : "";
    out.tune_known = tune_known_;
    out.info = info_;
    out.subtune = tune_known_ ? subtune_ : 0;
    out.subtunes = subtunes_;
    out.length_ms = length_ms_;
    if (loaded() && sample_rate_ > 0) {
        out.elapsed_ms =
            static_cast<Millis>(seams_.backend->position() * 1000 / static_cast<std::uint64_t>(sample_rate_));
    }
    out.sample_rate = sample_rate_;
    out.engine = engine_;
    out.chips = chips_;
    out.model = model_;
    out.clock = c64_clock_;
    out.model_forced = model_forced_;
    out.clock_forced = clock_forced_;
    for (int chip = 0; chip < 3; ++chip) {
        out.filter_on[chip] = filter_on_[chip];
        for (int voice = 0; voice < 3; ++voice) out.muted[chip][voice] = muted_[chip][voice];
    }
    out.chip = chip_;
    return out;
}

const std::vector<Entry>& Player::queue() const { return queue_.order(); }
std::size_t Player::place() const { return queue_.place(); }

}  // namespace spz
