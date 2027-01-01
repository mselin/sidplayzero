// SPDX-License-Identifier: GPL-3.0-or-later
// "Fetch missing" (SPEC-174).
//
// The job asks for one file, waits until that is over, lets kPauseMs pass and asks for the next. The pause and the
// limit of one go are there for the server, which others use too. Nothing is queued ahead: whatever the user wants to
// play meanwhile has the fetch worker as soon as the file in flight is done.
//
// While the job runs, either a file is in flight or the timer of the pause is set. "Stop" waits for the first, which is
// then whole on the card, and ends the job at once during the second.
#include "spz/playlist_fetch.h"

#include <algorithm>
#include <utility>

namespace spz {

FetchMissing::FetchMissing(Clock* clock, Files* files, const std::string& root, const EntryResolver* resolver,
                           PlaylistTuneFetcher* fetcher, NoticeGate* gate, FetchMissingListener* listener)
    : clock_(clock), files_(files), root_(root), resolver_(resolver), fetcher_(fetcher), gate_(gate),
      listener_(listener) {}

FetchMissing::~FetchMissing() {
    if (timer_set_) clock_->cancel(timer_);
}

// ---- Starting ----------------------------------------------------------------------------------------------------

void FetchMissing::start(const std::vector<Entry>& entries) {
    if (state_.running || waiting_for_gate_) return;
    if (gate_ == nullptr) {
        go(entries);
        return;
    }
    waiting_for_gate_ = true;
    gate_->pass(lifetime_.guard([this, entries] {
                    waiting_for_gate_ = false;
                    go(entries);
                }),
                lifetime_.guard([this] { waiting_for_gate_ = false; }));
}

void FetchMissing::go(const std::vector<Entry>& entries) {
    todo_.clear();
    for (const Entry& entry : entries) {
        if (resolver_ == nullptr) break;
        const EntryFacts facts = resolver_->resolve(entry);
        if (facts.found != Found::Absent) continue;
        // A tune may be in the list more than once, with other subtunes.
        if (std::find(todo_.begin(), todo_.end(), facts.path) == todo_.end()) todo_.push_back(facts.path);
    }
    absent_ = static_cast<int>(todo_.size());
    if (todo_.size() > static_cast<std::size_t>(kMostInOneGo)) todo_.resize(kMostInOneGo);
    fetched_ = 0;
    stopping_ = false;
    in_flight_ = false;
    state_.running = true;
    state_.done = 0;
    state_.total = static_cast<int>(todo_.size());
    if (listener_ != nullptr) listener_->fetch_missing_progress(state_);
    ask_next();
}

// ---- One file after another --------------------------------------------------------------------------------------

void FetchMissing::ask_next() {
    timer_set_ = false;
    if (!state_.running || ended()) return;
    // SPEC-141: no request without room for it on the card.
    std::uint64_t free = 0;
    if (files_->free_bytes(root_, &free) != FileStatus::Ok || free < kRoomNeeded) {
        finish("MSG_CARD_FULL");
        return;
    }
    in_flight_ = true;
    fetcher_->fetch_for_playlist(todo_[static_cast<std::size_t>(state_.done)],
                                 lifetime_.guard([this](const std::string& failure) { file_done(failure); }));
}

void FetchMissing::file_done(const std::string& failure) {
    if (!in_flight_) return;
    in_flight_ = false;
    ++state_.done;
    if (failure.empty()) ++fetched_;
    if (listener_ != nullptr) listener_->fetch_missing_progress(state_);
    if (failure == "MSG_FETCH_NETWORK") {
        finish(failure);   // no network: the next file would fail the same way
        return;
    }
    if (ended()) return;
    timer_set_ = true;
    timer_ = clock_->call_after(kPauseMs, lifetime_.guard([this] { ask_next(); }));
}

// ---- Ending ------------------------------------------------------------------------------------------------------

// Ends the job if it is to stop or has nothing left to fetch.
bool FetchMissing::ended() {
    if (!stopping_ && state_.done < state_.total) return false;
    finish(stopping_ ? "" : "MSG_FETCHED_SOME");
    return true;
}

void FetchMissing::stop() {
    if (!state_.running) return;
    if (in_flight_) {
        stopping_ = true;
        return;
    }
    finish("");
}

void FetchMissing::finish(const std::string& message) {
    if (timer_set_) {
        clock_->cancel(timer_);
        timer_set_ = false;
    }
    state_.running = false;
    in_flight_ = false;
    stopping_ = false;
    ListsResult notice;
    notice.ok = message == "MSG_FETCHED_SOME";
    notice.message = message;
    notice.about["n"] = std::to_string(fetched_);
    notice.about["m"] = std::to_string(absent_ - fetched_);
    if (listener_ != nullptr) listener_->fetch_missing_ended(notice);
}

FetchMissingState FetchMissing::state() const { return state_; }

}  // namespace spz
