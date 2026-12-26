// SPDX-License-Identifier: GPL-3.0-or-later
// The queue (SPEC-062), and its random order (SPEC-065).
//
// Two lists are kept: the entries as they were given, which never change, and the order they are played in. The
// order is held as places in the first list, not as entries, because the same tune may be in a queue twice; when
// shuffle is switched off, only the place says which of the two is playing. order_ is made from the places
// whenever they change, so that a caller has the entries at hand.
//
// The difficult moment is the end of a shuffled round that repeats. The next round has an order of its own, and
// the fetch-ahead asks for its first entry before the player gets there. If each question made an order, the tune
// fetched ahead would not be the tune played. So the round is made at the first question and kept until next()
// takes it.
#include "spz/queue.h"

#include <numeric>
#include <utility>

namespace spz {

namespace {

// The places 0 to count - 1, as they are.
std::vector<std::size_t> places_in_order(std::size_t count) {
    std::vector<std::size_t> places(count);
    std::iota(places.begin(), places.end(), std::size_t{0});
    return places;
}

}  // namespace

// ---- Setting the queue -------------------------------------------------------------------------------------------

Queue::Queue(ShuffleGenerator* generator) : generator_(generator) {}

void Queue::set(const std::vector<Entry>& entries, std::size_t chosen, bool shuffle) {
    std::vector<Entry> given = entries;   // before clear(), since `entries` may be this queue's own list
    clear();
    if (given.empty()) return;
    original_ = std::move(given);
    if (chosen >= original_.size()) chosen = 0;
    places_ = places_in_order(original_.size());
    shuffled_ = shuffle && generator_ != nullptr;
    if (shuffled_) {
        places_.erase(places_.begin() + static_cast<std::ptrdiff_t>(chosen));
        shuffle_places(&places_, generator_);
        places_.insert(places_.begin(), chosen);
    } else {
        place_ = chosen;
    }
    arrange();
}

void Queue::clear() {
    original_.clear();
    order_.clear();
    places_.clear();
    place_ = 0;
    shuffled_ = false;
    forget_next_round();
}

void Queue::arrange() {
    order_.clear();
    order_.reserve(places_.size());
    for (const std::size_t at : places_) order_.push_back(original_[at]);
}

bool Queue::empty() const { return order_.empty(); }
std::size_t Queue::size() const { return order_.size(); }
const std::vector<Entry>& Queue::order() const { return order_; }
std::size_t Queue::place() const { return place_; }
const std::vector<Entry>& Queue::original() const { return original_; }
const Entry& Queue::current() const { return order_[place_]; }

// ---- Moving through it -------------------------------------------------------------------------------------------

bool Queue::next(bool repeat_all) {
    if (order_.empty()) return false;
    if (place_ + 1 < order_.size()) {
        ++place_;
        return true;
    }
    if (!repeat_all) return false;
    if (shuffled_) {
        make_next_round();
        places_ = next_round_;
        forget_next_round();
        arrange();
    }
    place_ = 0;
    return true;
}

void Queue::previous() {
    if (place_ > 0) --place_;
}

bool Queue::peek_next(bool repeat_all, Entry* out) {
    if (order_.empty()) return false;
    if (place_ + 1 < order_.size()) {
        if (out) *out = order_[place_ + 1];
        return true;
    }
    if (!repeat_all) return false;
    if (shuffled_) {
        make_next_round();
        if (out) *out = original_[next_round_.front()];
        return true;
    }
    if (out) *out = order_.front();
    return true;
}

// An empty round is one that has not been made: a queue that has entries has them all in every round.
void Queue::make_next_round() {
    if (!next_round_.empty()) return;
    next_round_ = places_in_order(original_.size());
    shuffle_places(&next_round_, generator_);
}

void Queue::forget_next_round() { next_round_.clear(); }

// ---- Switching shuffle while it plays ----------------------------------------------------------------------------

void Queue::set_shuffle(bool on) {
    if (order_.empty()) {
        shuffled_ = on && generator_ != nullptr;
        return;
    }
    if (on == shuffled_ || (on && generator_ == nullptr)) return;
    forget_next_round();
    if (on) {
        // The entries after the current one are permuted; those up to it stay where they are.
        std::vector<std::size_t> after(places_.begin() + static_cast<std::ptrdiff_t>(place_) + 1, places_.end());
        shuffle_places(&after, generator_);
        places_.resize(place_ + 1);
        places_.insert(places_.end(), after.begin(), after.end());
    } else {
        place_ = places_[place_];   // where the current entry is in the original order
        places_ = places_in_order(original_.size());
    }
    shuffled_ = on;
    arrange();
}

bool Queue::shuffled() const { return shuffled_; }

}  // namespace spz
