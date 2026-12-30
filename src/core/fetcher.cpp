// SPDX-License-Identifier: GPL-3.0-or-later
// The fetcher (SPEC-141, SPEC-143, SPEC-152): which tune is fetched, when, and who is told. The fetching of one is in
// fetch_tune.cpp.
//
// Two threads are at it. The UI thread asks and changes its mind; the fetch worker fetches, which may take long on a
// slow network. What they share is FetchState, under one mutex, and the mutex is never held during a fetch, so that asking
// never waits. The state is held by a shared pointer besides, since jobs and timers may outlast the Fetcher.
//
// At any time there is at most one of each of these:
//
//   - The tune to be played (`play`). The user looks at one tune, so a new wish replaces the one before, whatever
//     that was waiting for. Timers and answers of a wish that was replaced are told by `generation`.
//   - The fetch in flight (`fly_...`). It is often, but not always, that of the tune to be played: it may be a
//     fetch-ahead, a file of "Fetch missing", or one that was cancelled and has not noticed yet.
//   - A pump, the job on the fetch worker that takes the next fetch until there is none. While it runs nothing else
//     is posted there, so what goes first is decided here, at the last moment, and not by the order of posting.
//
// A request in flight for a tune that is now wanted for another reason is taken over, and not made again.
//
// Six unattended requests are allowed in any minute (SPEC-141). One takes its place in that limit when it is queued, and gives it back if no request came of it.
#include "spz/fetcher.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "fetch_tune.h"

namespace spz {

using hvsc_detail::FetchOutcome;

bool fetch_ahead_due(Millis length_ms, Millis elapsed_ms) {
    return length_ms > 0 && length_ms - elapsed_ms <= kFetchAheadMs;
}

// ---- The limit on unattended requests ----------------------------------------------------------------------------

namespace {

const Millis kMinuteMs = 60 * 1000;

// Not a place in the limit: of a request that a key asked for, or a file of "Fetch missing".
const std::int64_t kNoStamp = -1;

// The unattended requests of the last minute. A request's place is known by its stamp, the time it was asked for.
class UnattendedLimit {
public:
    bool allows(std::int64_t now) {
        forget_old(now);
        return stamps_.size() < static_cast<std::size_t>(kFetchUnattendedInAMinute);
    }
    std::int64_t take(std::int64_t now) {
        stamps_.push_back(now);
        return now;
    }
    // Gives a place back: no request was made.
    void give_back(std::int64_t stamp) {
        if (stamp == kNoStamp) return;
        const auto found = std::find(stamps_.begin(), stamps_.end(), stamp);
        if (found != stamps_.end()) stamps_.erase(found);
    }
    // How long until the oldest place is free; at least 1 ms.
    Millis wait(std::int64_t now) {
        forget_old(now);
        return stamps_.empty() ? 1 : std::max<Millis>(1, stamps_.front() + kMinuteMs - now);
    }

private:
    void forget_old(std::int64_t now) {
        while (!stamps_.empty() && stamps_.front() <= now - kMinuteMs) stamps_.pop_front();
    }
    std::deque<std::int64_t> stamps_;
};

// SPEC-069's failures that SPEC-143 rests after, when an unattended fetch or a fetch-ahead fails so.
bool rests_after(const std::string& message) {
    return message == "MSG_FETCH_NETWORK" || message == "MSG_FETCH_TOO_LARGE" || message == "MSG_CARD_FULL" ||
           message == "MSG_CANNOT_WRITE";
}

}  // namespace

// ---- What the two threads share ----------------------------------------------------------------------------------

// Unless a function says otherwise, it is called with the lock held.
struct FetchState : std::enable_shared_from_this<FetchState> {
    struct Queued {
        std::string path;
        std::int64_t stamp = kNoStamp;
    };

    FetchAnswer ask_playlist(const std::string& path);
    FetchAnswer ask_ahead(const std::string& path);
    FetchAnswer ask_play(std::unique_lock<std::mutex>* lock, const std::string& path, FetchWhy why);
    FetchAnswer ask_unattended(const std::string& path);
    void take_over(const std::string& path, FetchWhy why);
    void queue_play(const std::string& path, FetchWhy why, std::int64_t stamp, bool tell_started);

    void start_waiting(const std::string& path, FetchWhy why, std::int64_t now);
    void wait_over(const std::string& path, FetchWhy why, std::uint64_t waited);
    void ask_notice(std::unique_lock<std::mutex>* lock, const std::string& path, FetchWhy why);

    void end_wait();
    void cancel_flight();
    void forget_play(const std::string& keep);
    template <typename Which>
    void drop_aheads(Which which);

    void ensure_pump();
    void pump();
    bool take_next(std::string* path);
    void finished(const std::string& path, const FetchOutcome& outcome);

    FetcherParts p;
    FetchListener* listener = nullptr;
    mutable std::mutex mutex;

    // The tune to be played.
    enum class Play { None, Timer, Asking, Queued, Flying };
    Play play = Play::None;
    std::string play_path;
    FetchWhy play_why = FetchWhy::Chosen;
    std::int64_t play_stamp = kNoStamp;
    Clock::TimerId timer = 0;
    std::uint64_t generation = 0;   // changes whenever the tune to be played is forgotten

    std::deque<Queued> aheads, playlist;
    bool pump_posted = false;

    // The fetch in flight.
    bool flying = false;
    std::string fly_path;
    FetchWhy fly_why = FetchWhy::Chosen;
    std::int64_t fly_stamp = kNoStamp;
    std::atomic<bool> fly_cancel{false};   // what the fetch looks at
    bool fly_unwanted = false;             // it was cancelled, and has not been taken over since

    std::set<std::string> present;                     // fetched, or found on the device, in this run
    std::map<std::string, std::string> ahead_failed;   // a fetch-ahead's failure, for the entry's turn
    UnattendedLimit limit;
    std::int64_t rest_until = -1;                      // SPEC-143
};

struct Fetcher::Impl {
    std::shared_ptr<FetchState> state;
};

namespace {

bool has(const std::deque<FetchState::Queued>& queue, const std::string& path) {
    return std::any_of(queue.begin(), queue.end(), [&path](const FetchState::Queued& q) { return q.path == path; });
}

}  // namespace

// ---- Asking for a tune -------------------------------------------------------------------------------------------

FetchAnswer Fetcher::request(const std::string& path, FetchWhy why) {
    FetchState& s = *impl_->state;
    std::unique_lock<std::mutex> lock(s.mutex);
    if (why == FetchWhy::Playlist) return s.ask_playlist(path);
    if (why == FetchWhy::Ahead) return s.ask_ahead(path);
    return s.ask_play(&lock, path, why);
}

FetchAnswer FetchState::ask_playlist(const std::string& path) {
    playlist.push_back({path, kNoStamp});
    ensure_pump();
    return FetchAnswer::Fetching;
}

FetchAnswer FetchState::ask_ahead(const std::string& path) {
    if (present.count(path) > 0) return FetchAnswer::Present;
    if (flying && fly_path == path) return FetchAnswer::Fetching;
    if ((play == Play::Queued || play == Play::Flying) && play_path == path) return FetchAnswer::Fetching;
    if (has(aheads, path)) return FetchAnswer::Fetching;
    const std::int64_t now = p.clock->now_ms();
    if (!p.gate->accepted()) return FetchAnswer::NoticeNeeded;
    if (now < rest_until) return FetchAnswer::Resting;
    if (!limit.allows(now)) return FetchAnswer::OverLimit;
    ahead_failed.erase(path);
    aheads.push_back({path, limit.take(now)});
    ensure_pump();
    return FetchAnswer::Fetching;
}

// Whatever the answer, the tune that was to be played before is forgotten, unless it is this one.
FetchAnswer FetchState::ask_play(std::unique_lock<std::mutex>* lock, const std::string& path, FetchWhy why) {
    if (present.count(path) > 0) {
        forget_play("");
        return FetchAnswer::Present;
    }
    if (flying && fly_path == path && fly_why != FetchWhy::Playlist) {
        take_over(path, why);
        return FetchAnswer::Fetching;
    }
    if (why == FetchWhy::Unattended) return ask_unattended(path);
    forget_play(path);
    if (why == FetchWhy::Stepped) {
        start_waiting(path, why, p.clock->now_ms());
        return FetchAnswer::Waiting;
    }
    if (!p.gate->accepted()) {
        ask_notice(lock, path, why);
        return FetchAnswer::AskingNotice;
    }
    queue_play(path, why, kNoStamp, false);
    return FetchAnswer::Fetching;
}

FetchAnswer FetchState::ask_unattended(const std::string& path) {
    const std::int64_t now = p.clock->now_ms();
    const auto refuse = [this](FetchAnswer answer) {
        forget_play("");
        return answer;
    };
    if (ahead_failed.count(path) > 0) return refuse(FetchAnswer::Failed);
    if (!p.gate->accepted()) return refuse(FetchAnswer::NoticeNeeded);
    if (now < rest_until) return refuse(FetchAnswer::Resting);
    forget_play(path);
    // A fetch-ahead of this tune that has not begun becomes its request, with its place in the limit.
    const auto ahead = std::find_if(aheads.begin(), aheads.end(), [&path](const Queued& q) { return q.path == path; });
    if (ahead != aheads.end()) {
        const std::int64_t stamp = ahead->stamp;
        aheads.erase(ahead);
        queue_play(path, FetchWhy::Unattended, stamp, false);
        return FetchAnswer::Fetching;
    }
    if (!limit.allows(now)) {
        start_waiting(path, FetchWhy::Unattended, now);
        return FetchAnswer::Waiting;
    }
    queue_play(path, FetchWhy::Unattended, limit.take(now), false);
    return FetchAnswer::Fetching;
}

// The request in flight is this tune's, and what it comes to is told as `why`. It may have been cancelled a moment
// ago, and may have noticed: finished() sees to that.
void FetchState::take_over(const std::string& path, FetchWhy why) {
    forget_play(path);
    fly_cancel = false;
    fly_unwanted = false;
    fly_why = why;
    play = Play::Flying;
    play_path = path;
    play_why = why;
}

void FetchState::queue_play(const std::string& path, FetchWhy why, std::int64_t stamp, bool tell_started) {
    play = Play::Queued;
    play_path = path;
    play_why = why;
    play_stamp = stamp;
    drop_aheads([&path](const Queued& q) { return q.path == path; });   // it is this request now
    if (tell_started) {
        p.ui->post([self = shared_from_this(), path] {
            if (self->listener) self->listener->fetch_started(path);
        });
    }
    ensure_pump();
}

// ---- Waiting before a request ------------------------------------------------------------------------------------

void FetchState::start_waiting(const std::string& path, FetchWhy why, std::int64_t now) {
    play = Play::Timer;
    play_path = path;
    play_why = why;
    const Millis wait = why == FetchWhy::Unattended ? limit.wait(now) : kFetchStepWaitMs;
    const std::uint64_t waited = generation;
    std::weak_ptr<FetchState> weak = shared_from_this();
    timer = p.clock->call_after(wait, [weak, path, why, waited] {
        if (std::shared_ptr<FetchState> self = weak.lock()) self->wait_over(path, why, waited);
    });
}

// A Stepped tune's 700 ms are over, or an Unattended one's turn in the limit has come. Called without the lock.
void FetchState::wait_over(const std::string& path, FetchWhy why, std::uint64_t waited) {
    std::unique_lock<std::mutex> lock(mutex);
    if (generation != waited || play != Play::Timer || play_path != path) return;
    timer = 0;
    if (why == FetchWhy::Stepped && !p.gate->accepted()) {
        ask_notice(&lock, path, why);
        return;
    }
    std::int64_t stamp = kNoStamp;
    if (why == FetchWhy::Unattended) {
        const std::int64_t now = p.clock->now_ms();
        if (!limit.allows(now)) {   // a fetch-ahead has taken the place: wait on
            start_waiting(path, why, now);
            return;
        }
        stamp = limit.take(now);
    }
    queue_play(path, why, stamp, true);
}

// The notice, for a request that a key asked for (SPEC-152). It unlocks the lock: the gate may answer at once, and
// the answer takes it.
void FetchState::ask_notice(std::unique_lock<std::mutex>* lock, const std::string& path, FetchWhy why) {
    play = Play::Asking;
    play_path = path;
    play_why = why;
    const std::uint64_t asked = generation;
    std::shared_ptr<FetchState> self = shared_from_this();
    lock->unlock();
    p.gate->ask(
        [self, path, why, asked] {
            std::lock_guard<std::mutex> again(self->mutex);
            if (self->generation != asked || self->play != Play::Asking) return;
            self->queue_play(path, why, kNoStamp, true);
        },
        [self, path, asked] {
            {
                std::lock_guard<std::mutex> again(self->mutex);
                if (self->generation != asked || self->play != Play::Asking) return;
                self->play = Play::None;
            }
            self->p.ui->post([self, path] {
                if (self->listener) self->listener->fetch_cancelled(path);
            });
        });
}

// ---- Changing one's mind -----------------------------------------------------------------------------------------

void Fetcher::cancel_play() {
    FetchState& s = *impl_->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    s.end_wait();
    if (s.play == FetchState::Play::Flying && s.flying && s.fly_path == s.play_path) s.cancel_flight();
    s.play = FetchState::Play::None;
}

void Fetcher::cancel_playlist() {
    std::lock_guard<std::mutex> lock(impl_->state->mutex);
    impl_->state->playlist.clear();
}

void FetchState::end_wait() {
    if (timer != 0) p.clock->cancel(timer);
    timer = 0;
    ++generation;
    limit.give_back(play_stamp);
    play_stamp = kNoStamp;
}

void FetchState::cancel_flight() {
    fly_cancel = true;
    fly_unwanted = true;
}

// Forgets the tune to be played: its wait, its question, and its request if that is in flight. The fetch-aheads
// belong to the tune that was playing, and go too, unless `keep` is their path. A playlist's file never does.
void FetchState::forget_play(const std::string& keep) {
    end_wait();
    if (flying && fly_why != FetchWhy::Playlist && fly_path != keep) cancel_flight();
    play = Play::None;
    drop_aheads([&keep](const Queued& q) { return q.path != keep; });
}

template <typename Which>
void FetchState::drop_aheads(Which which) {
    for (const Queued& queued : aheads) {
        if (which(queued)) limit.give_back(queued.stamp);
    }
    aheads.erase(std::remove_if(aheads.begin(), aheads.end(), which), aheads.end());
}

// ---- On the fetch worker -----------------------------------------------------------------------------------------

void FetchState::ensure_pump() {
    if (pump_posted) return;
    pump_posted = true;
    p.fetch_worker->post([self = shared_from_this()] { self->pump(); });
}

// Called without the lock.
void FetchState::pump() {
    // Whatever comes, the pump is never left marked as posted, nor a fetch as in flight: that would stop
    // every fetch after it (A8).
    struct Ended {
        explicit Ended(FetchState* of) : s(of) {}
        ~Ended() {
            if (clean) return;
            std::lock_guard<std::mutex> lock(s->mutex);
            s->pump_posted = false;
            s->flying = false;
            if (s->play == Play::Flying) s->play = Play::None;
        }
        FetchState* s;
        bool clean = false;
    } ended(this);
    std::string path;
    while (take_next(&path)) {
        // A fetch that throws (a seam that fails in a way it does not report) has failed, and is told so.
        FetchOutcome outcome;
        try {
            outcome = hvsc_detail::fetch_tune(p, path, fly_cancel);
        } catch (...) {
            outcome = FetchOutcome();
            outcome.message = "MSG_CANNOT_WRITE";
        }
        finished(path, outcome);
    }
    ended.clean = true;
}

// The next fetch, which is in flight from here on: the tune to be played, then the fetch-aheads, then the files of
// "Fetch missing". False if there is none; the pump is then over, and that is marked under the same lock, so that no
// request falls between. Called without the lock.
bool FetchState::take_next(std::string* path) {
    std::lock_guard<std::mutex> lock(mutex);
    if (play == Play::Queued) {
        *path = play_path;
        fly_why = play_why;
        fly_stamp = play_stamp;
        play_stamp = kNoStamp;
        play = Play::Flying;
    } else if (!aheads.empty() || !playlist.empty()) {
        fly_why = !aheads.empty() ? FetchWhy::Ahead : FetchWhy::Playlist;
        std::deque<Queued>& from = !aheads.empty() ? aheads : playlist;
        *path = from.front().path;
        fly_stamp = from.front().stamp;
        from.pop_front();
    } else {
        pump_posted = false;
        return false;
    }
    flying = true;
    fly_path = *path;
    fly_cancel = false;
    return true;
}

// After a fetch: what is remembered, what is told, and to whom. Called without the lock.
void FetchState::finished(const std::string& path, const FetchOutcome& outcome) {
    std::lock_guard<std::mutex> lock(mutex);
    const FetchWhy why = fly_why;
    const bool was_play = play == Play::Flying && play_path == path;
    const bool unwanted = std::exchange(fly_unwanted, false);
    flying = false;
    if (!outcome.requested) limit.give_back(fly_stamp);
    fly_stamp = kNoStamp;
    if (outcome.cancelled) {
        // Taken over after it had been cancelled: the tune to be played is asked for again.
        if (was_play) play = unwanted ? Play::None : Play::Queued;
        return;
    }
    if (was_play) play = Play::None;
    if (outcome.message.empty()) {
        present.insert(path);
        ahead_failed.erase(path);
        p.ui->post([self = shared_from_this(), path, why, arrived = outcome.arrived] {
            if (arrived && self->p.arrivals) self->p.arrivals->tune_arrived(path);
            if (self->listener) self->listener->fetched(path, why);
        });
        return;
    }
    if (why == FetchWhy::Ahead) ahead_failed[path] = outcome.message;
    if ((why == FetchWhy::Ahead || why == FetchWhy::Unattended) && rests_after(outcome.message)) {
        rest_until = p.clock->now_ms() + kFetchRestMs;
    }
    p.ui->post([self = shared_from_this(), path, why, message = outcome.message] {
        if (self->listener) self->listener->fetch_failed(path, why, message);
    });
}

// ---- The fetcher itself, and what it can be asked ----------------------------------------------------------------

Fetcher::Fetcher(const FetcherParts& parts) : impl_(new Impl) {
    impl_->state = std::make_shared<FetchState>();
    impl_->state->p = parts;
}

Fetcher::~Fetcher() {
    FetchState& s = *impl_->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.timer != 0) s.p.clock->cancel(s.timer);
    s.timer = 0;
    s.listener = nullptr;
    s.fly_cancel = true;
    s.aheads.clear();
    s.playlist.clear();
    s.play = FetchState::Play::None;
}

void Fetcher::set_listener(FetchListener* listener) {
    std::lock_guard<std::mutex> lock(impl_->state->mutex);
    impl_->state->listener = listener;
}

bool Fetcher::fetching(const std::string& path) const {
    const FetchState& s = *impl_->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.flying && s.fly_path == path && !s.fly_cancel) return true;
    if (s.play != FetchState::Play::None && s.play_path == path) return true;
    return has(s.aheads, path) || has(s.playlist, path);
}

std::string Fetcher::ahead_failure(const std::string& path) const {
    const FetchState& s = *impl_->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto found = s.ahead_failed.find(path);
    return found == s.ahead_failed.end() ? "" : found->second;
}

}  // namespace spz
