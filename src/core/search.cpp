// SPDX-License-Identifier: GPL-3.0-or-later
// Searching (SPEC-162, SPEC-164): one pass over the index, comparing bytes.
//
// There is no table of words. A table would take memory, which is short (FIND-033), and work at every tune that
// comes or goes; one pass over the search texts is allowed 2 s and needs neither. What makes it a plain comparison
// is done beforehand, in search_text.cpp.
//
// The pass holds the index's lock from beginning to end, so what it finds is one state of the index.
#include "spz/search.h"

#include <algorithm>
#include <mutex>
#include <string_view>

namespace spz {

// ---- What the user typed -----------------------------------------------------------------------------------------

std::vector<std::string> query_words(const std::string& query) {
    const std::string text = search_text(query, "", "", "");
    std::vector<std::string> words;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(' ', start);
        if (end == std::string::npos) end = text.size();
        if (end > start) words.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return words;
}

// ---- Whether a tune fits -----------------------------------------------------------------------------------------

namespace {

// Whether `word` is the beginning of some word of `text`, whose words are separated by single spaces.
bool begins_a_word(std::string_view text, const std::string& word) {
    std::size_t at = text.find(word);
    while (at != std::string_view::npos) {
        if (at == 0 || text[at - 1] == ' ') return true;
        at = text.find(word, at + 1);
    }
    return false;
}

// SPEC-164: whether a record fits the filter. A tune whose header says "either" or "unknown" for its chip
// model or its clock fits any choice of that line.
bool fits(const IndexEntry& record, const SearchFilter& filter) {
    if (!filter.is_set()) return true;
    if (!record.present()) return false;
    const SidModel model = record.model();
    const C64Clock clock = record.clock();
    const int year = record.year();
    if (filter.model != SidModel::FromTune && model != SidModel::FromTune && model != filter.model) return false;
    if (filter.clock != C64Clock::FromTune && clock != C64Clock::FromTune && clock != filter.clock) return false;
    if (filter.first_year != 0 && (year == 0 || year < filter.first_year)) return false;
    if (filter.last_year != 0 && (year == 0 || year > filter.last_year)) return false;
    return true;
}

}  // namespace

bool SearchFilter::is_set() const {
    return model != SidModel::FromTune || clock != C64Clock::FromTune || first_year != 0 || last_year != 0;
}

// ---- The pass ----------------------------------------------------------------------------------------------------

SearchResults search(const Index& index, const std::string& query, const SearchFilter& filter) {
    SearchResults results;
    std::vector<std::string> words = query_words(query);
    if (words.empty()) return results;
    results.searched = true;
    // The longest word first: it is the one least often found, so a record is passed over soonest.
    std::sort(words.begin(), words.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });

    std::lock_guard<std::mutex> lock(index.mutex_);
    const Millis start = index.clock_->now_ms();
    const std::size_t count = index.records_.size();
    for (std::size_t i = 0; i < count; ++i) {
        // The clock is asked once in 256 records.
        if ((i & 255u) == 0 && i > 0 && index.clock_->now_ms() - start > kSearchLimitMs) {
            results.cut_short = true;
            break;
        }
        const IndexEntry& record = index.records_[i];
        const bool all = std::all_of(words.begin(), words.end(), [&record](const std::string& word) {
            return begins_a_word(record.search_text(), word);
        });
        if (!all || !fits(record, filter)) continue;
        ++results.total;
        if (static_cast<int>(results.hits.size()) == kMaxSearchHits) continue;   // counted all the same
        results.hits.push_back(SearchHit{std::string(record.path()), record.present()});
    }
    return results;
}

}  // namespace spz
