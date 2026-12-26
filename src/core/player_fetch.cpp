// SPDX-License-Identifier: GPL-3.0-or-later
// The player, chapter three: a tune that is not on the device (SPEC-069, SPEC-141, SPEC-143).
//
// HVSC can be browsed without having it: the listing names every tune, and a tune is fetched when it is
// played. An entry with no file is therefore one of two things. It is absent when the listing has it, and can
// be fetched. It is missing when nothing knows it, and cannot.
//
// HVSC's server is somebody else's, so requests are kept to what a listener needs. How the entry was reached
// decides when one is made:
//
//   Reach::Key          at once: the user chose this tune
//   Reach::Step         after kStepWaitMs, so that stepping past a tune does not fetch it
//   Reach::Unattended   when the fetcher allows it, which keeps count of what was fetched with nobody there
//
// So that music does not stop between two songs, the next entry is fetched while this one still plays. That is
// the fetch-ahead, `ahead_`. It can be overtaken by events: the song may end, or a key be pressed, before the
// answer comes. When its entry becomes the current one, whatever state it is in is taken over.
//
// At most one fetch is in flight, and `fetch_token_` is its number; answers to older ones are recognised by it.
#include "spz/player.h"

namespace spz {

namespace {

// A fetcher that gives no reason has not reached the server.
std::string failure_of(const FetchResult& result) {
    return result.message.empty() ? "MSG_FETCH_NETWORK" : result.message;
}

}  // namespace

// ---- The current entry has no file -------------------------------------------------------------------------------

void Player::missing() {
    tune_known_ = false;
    subtune_ = 0;
    subtunes_ = 0;
    length_ms_ = 0;
    if (reach_ == Reach::Unattended) {
        pass_over();                    // and its message is not shown
        return;
    }
    if (fetch_in_flight_) give_up_fetches();
    fail("MSG_ENTRY_MISSING");
}

// `lengths` are the listing's, one for each subtune: all that is known of the tune until it has been fetched.
void Player::absent(const std::vector<Millis>& lengths) {
    tune_known_ = false;
    subtune_ = 0;
    subtunes_ = static_cast<int>(lengths.size());
    length_ms_ = lengths.empty() ? 0 : lengths.front();
    if (just_fetched_) {                // fetched, and yet not there: it could not be put in its place
        fail("MSG_CANNOT_WRITE");
        return;
    }
    if (ahead_.path != entry_.path) {
        // Whatever was being fetched was for another tune. A key that plays this one at once asks for it
        // (fetch() then cancels the other); otherwise it is given up now.
        if (reach_ != Reach::Key && fetch_in_flight_) give_up_fetches();
        ahead_ = Ahead();
    }
    switch (reach_) {
        case Reach::Key:
            request(true);
            break;
        case Reach::Step:
            wait_to_fetch(kStepWaitMs);
            break;
        case Reach::Unattended:
            absent_unattended();
            break;
    }
}

// Here `ahead_` is empty, or it is this entry's.
void Player::absent_unattended() {
    if (present_only_) {
        pass_over();
    } else if (ahead_.in_flight) {
        request(false);                 // the fetch-ahead is still running: its request is taken over
    } else if (ahead_.done && !ahead_.fetched) {
        const std::string message = ahead_.message;
        ahead_ = Ahead();
        fail(message);                  // it failed while the song played: that is this entry's failure
    } else {
        ask_unattended();
    }
}

// ---- Waiting before a request ------------------------------------------------------------------------------------

void Player::wait_to_fetch(Millis wait) {
    state_ = PlayerState::Waiting;
    wait_timer_ = timer(wait, &Player::wait_over);
    notify();
}

void Player::wait_over() {
    wait_timer_ = 0;
    if (state_ != PlayerState::Waiting) return;
    if (reach_ == Reach::Unattended) {
        ask_unattended();
        return;
    }
    if (ahead_.path == entry_.path && ahead_.done && ahead_.fetched) {
        ahead_ = Ahead();
        load_current(want_subtune_);    // it came meanwhile
        return;
    }
    request(true);                      // a key reached it; a fetch-ahead still in flight is taken over
}

void Player::ask_unattended() {
    if (!seams_.fetcher) {
        pass_over();
        return;
    }
    Millis wait = 0;
    switch (seams_.fetcher->unattended(&wait)) {
        case UnattendedFetch::Allowed:
            request(false);
            break;
        case UnattendedFetch::Later:
            wait_to_fetch(wait);
            break;
        case UnattendedFetch::NotNow:
            pass_over();
            break;
        case UnattendedFetch::NoticeNeeded:
            if (!notice_needed_said_) {
                notice_needed_said_ = true;
                notice("MSG_NOTICE_NEEDED");
            }
            pass_over();
            break;
    }
}

// ---- The request, and its answer ---------------------------------------------------------------------------------

void Player::request(bool attended) {
    if (!seams_.fetcher) {
        fail("MSG_FETCH_NETWORK");
        return;
    }
    state_ = PlayerState::Fetching;
    if (ahead_.path == entry_.path) ahead_ = Ahead();
    fetch_in_flight_ = true;
    const std::uint64_t token = ++fetch_token_;
    const std::uint64_t generation = generation_;
    const Lifetime::Token alive = lifetime_.token();
    notify();
    seams_.fetcher->fetch(entry_.path, attended, [this, alive, generation, token](const FetchResult& result) {
        if (alive.alive()) fetch_answer(generation, token, result);
    });
}

// A fetched tune is loaded like any other: the answer only says that the file should be there now.
void Player::fetch_answer(std::uint64_t generation, std::uint64_t token, const FetchResult& result) {
    if (token == fetch_token_) fetch_in_flight_ = false;
    if (generation != generation_ || state_ != PlayerState::Fetching) return;
    if (result.fetched) {
        just_fetched_ = true;
        load_current(want_subtune_);
    } else {
        fail(failure_of(result));
    }
}

void Player::give_up_fetches() {
    if (fetch_in_flight_ && seams_.fetcher) seams_.fetcher->cancel();
    fetch_in_flight_ = false;
    ahead_ = Ahead();
}

// ---- The fetch-ahead ---------------------------------------------------------------------------------------------

// Decided once for a song, when kFetchAheadMs of it are left. The timer is set again after a pause, because
// the song's time stood still and the clock's did not.
void Player::arm_ahead() {
    cancel_timer(&ahead_timer_);
    if (ahead_asked_ || state_ != PlayerState::Playing || length_samples_ == 0 || sample_rate_ <= 0) return;
    const WhenSongEnds mode = when_song_ends();
    if (mode == WhenSongEnds::Repeat || mode == WhenSongEnds::Stop || next_is_subtune()) return;
    const std::uint64_t at = seams_.backend->position();
    const std::uint64_t left = length_samples_ > at ? length_samples_ - at : 0;
    const Millis left_ms = static_cast<Millis>(left * 1000 / static_cast<std::uint64_t>(sample_rate_));
    if (left_ms <= kFetchAheadMs) {
        ahead_due();
    } else {
        ahead_timer_ = timer(left_ms - kFetchAheadMs, &Player::arm_ahead);
    }
}

void Player::ahead_due() {
    ahead_asked_ = true;
    Entry next;
    if (!queue_.peek_next(repeat_all(), &next)) return;
    // Whether it is on the device is found out on the worker.
    const Lifetime::Token alive = lifetime_.token();
    const std::uint64_t generation = generation_;
    const std::string file = full_path(next.path);
    Files* files = seams_.files;
    Executor* ui = seams_.ui;
    const bool has_listing = listing_ && listing_->is_open();
    Listing listing;
    if (has_listing) listing = *listing_;
    const std::string path = next.path;
    seams_.worker->post([this, alive, generation, file, files, ui, has_listing, listing, path] {
        FileInfo info;
        const bool present = files && files->info(file, &info) == FileStatus::Ok;
        ListedTune listed;
        const bool in_listing = has_listing && listing.by_path(path, &listed);
        ui->post([this, alive, generation, path, present, in_listing] {
            if (alive.alive()) ahead_checked(generation, path, present, in_listing);
        });
    });
}

void Player::ahead_checked(std::uint64_t generation, const std::string& path, bool present, bool listed) {
    if (generation != generation_ || !loaded() || present || !listed || !seams_.fetcher) return;
    if (fetch_in_flight_) return;
    Millis wait = 0;
    if (seams_.fetcher->unattended(&wait) != UnattendedFetch::Allowed) return;   // and nothing is said now
    ahead_ = Ahead();
    ahead_.path = path;
    ahead_.in_flight = true;
    ahead_.token = ++fetch_token_;
    fetch_in_flight_ = true;
    const std::uint64_t token = ahead_.token;
    const Lifetime::Token alive = lifetime_.token();
    seams_.fetcher->fetch_ahead(path, [this, alive, token](const FetchResult& result) {
        if (alive.alive()) ahead_answer(token, result);
    });
}

void Player::ahead_answer(std::uint64_t token, const FetchResult& result) {
    if (token == fetch_token_) fetch_in_flight_ = false;
    if (token != ahead_.token || !ahead_.in_flight) return;
    // Remembered for the entry it is for; the player's state is not touched.
    ahead_.in_flight = false;
    ahead_.done = true;
    ahead_.fetched = result.fetched;
    ahead_.message = result.fetched ? "" : failure_of(result);
}

}  // namespace spz
