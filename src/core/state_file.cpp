// SPDX-License-Identifier: GPL-3.0-or-later
// What the app remembers between runs, and state.ini (SPEC-131, SPEC-133).
//
// What is remembered changes with every step of the highlight, so it is not written at every change: the first change
// that is not yet saved starts two seconds, and what is remembered at their end is written. More changes do not start
// them again, or a highlight that keeps moving would never be saved.
//
// Two threads may write: the save worker when the two seconds are over, and whoever calls save_now(). Every change has
// a number, and a text to be written carries the number of its last change; a text that is older than what the file
// holds is not written over it. The text is made under one lock and written under another, so that the UI thread, which
// changes what is remembered, never waits for the card.
#include "spz/state_file.h"

#include <set>
#include <utility>

#include "keep_lines.h"
#include "spz/limits.h"
#include "spz/paths.h"
#include "spz/safe_file.h"
#include "spz/text.h"

namespace spz {

namespace {

// ---- What each key may hold --------------------------------------------------------------------------------------

bool is_file_url(const std::string& path) {
    const std::string scheme = "file://";
    return path.size() > scheme.size() + 1 && path.compare(0, scheme.size(), scheme) == 0 &&
           path[scheme.size()] == '/';
}

// The keys of SPEC-131's table, one by one, in its order, which is also the order in which keys the file does not have
// yet are added. `set` takes the file's value; false for one that is not allowed, which costs that key alone. `text`
// gives what the file writes; false when the key has nothing to hold and is left out.
struct Row {
    const char* key;
    bool (*set)(State*, const std::string&);
    bool (*text)(const State&, std::string*);
};

// A number from `lowest` to `highest`.
bool set_number(const std::string& text, std::size_t digits, int lowest, int highest, int* out) {
    const int number = text::small_number(text, digits);
    if (number < lowest || number > highest) return false;
    *out = number;
    return true;
}

bool set_text(bool allowed, const std::string& text, std::string* out) {
    if (allowed && keep::fits_a_line(text)) {
        *out = text;
        return true;
    }
    return false;
}

bool text_if(bool holds, const std::string& text, std::string* out) {
    if (holds) *out = text;
    return holds;
}

using S = State;
using Text = std::string;

const Row kRows[] = {
    {"browser_folder", [](S* s, const Text& t) { return set_text(!t.empty() && t[0] == '/', t, &s->browser_folder); },
     [](const S& s, Text* out) { return text_if(!s.browser_folder.empty(), s.browser_folder, out); }},
    {"browser_entry",
     [](S* s, const Text& t) { return set_text(t.find('/') == Text::npos, t, &s->browser_entry); },
     [](const S& s, Text* out) { return text_if(!s.browser_entry.empty(), s.browser_entry, out); }},
    // SPEC-154: a path from outside is checked; one that is no collection path is dropped, and that is no fault.
    {"current_path",
     [](S* s, const Text& t) {
         if (!set_text(is_collection_path(t) || is_file_url(t), t, &s->current_path)) s->current_path.clear();
         return true;
     },
     [](const S& s, Text* out) { return text_if(!s.current_path.empty(), s.current_path, out); }},
    {"current_subtune", [](S* s, const Text& t) { return set_number(t, 3, 0, 256, &s->current_subtune); },
     [](const S& s, Text* out) { return text_if(!s.current_path.empty(), std::to_string(s.current_subtune), out); }},
    {"queue_kind",
     [](S* s, const Text& t) {
         return set_text(t == "folder" || t == "search" || t == "playlist", t, &s->queue_kind);
     },
     [](const S& s, Text* out) { return text_if(!s.queue_kind.empty(), s.queue_kind, out); }},
    // The one text that is written even when it is empty, so that a queue's kind never stands without its source.
    {"queue_source", [](S* s, const Text& t) { return set_text(true, t, &s->queue_source); },
     [](const S& s, Text* out) { return text_if(!s.queue_kind.empty(), s.queue_source, out); }},
    {"queue_place", [](S* s, const Text& t) { return set_number(t, 6, 0, 999999, &s->queue_place); },
     [](const S& s, Text* out) { return text_if(!s.queue_kind.empty(), std::to_string(s.queue_place), out); }},
    {"notice_accepted", [](S* s, const Text& t) { return keep::on_off(t, &s->notice_accepted); },
     [](const S& s, Text* out) { return text_if(s.notice_accepted, "on", out); }},
    {"hvsc_complete_release", [](S* s, const Text& t) { return set_number(t, 6, 1, 999999, &s->hvsc_complete_release); },
     [](const S& s, Text* out) {
         return text_if(s.hvsc_complete_release > 0, std::to_string(s.hvsc_complete_release), out);
     }},
    {"backlight_saved", [](S* s, const Text& t) { return set_number(t, 3, 0, 100, &s->backlight_saved); },
     [](const S& s, Text* out) { return text_if(s.backlight_saved >= 0, std::to_string(s.backlight_saved), out); }},
};

const Row* row_of(const std::string& key) {
    for (const Row& row : kRows) {
        if (key == row.key) return &row;
    }
    return nullptr;
}

// A key's line, or "" when it is left out. So is a value that could not be read back as it is, such as a file's name
// that is not UTF-8: the file stays text.
std::string line_of(const State& state, const Row& row) {
    std::string value;
    if (!row.text(state, &value) || !keep::fits_a_line(value)) return "";
    return row.key + (" = " + value) + "\n";
}

StateRead read_full(const Bytes& file, keep::Lines* lines) {
    std::set<std::string> known;
    for (const Row& row : kRows) known.insert(row.key);
    StateRead read;
    *lines = keep::read_lines(file, FileKind::State, known);
    read.used = lines->used;
    read.fault = lines->fault;
    for (const auto& pair : lines->values) {
        if (!row_of(pair.first)->set(&read.state, pair.second)) read.fault = true;
    }
    return read;
}

}  // namespace

StateRead read_state(const Bytes& file) {
    keep::Lines lines;
    return read_full(file, &lines);
}

// ---- The file, and what is remembered ----------------------------------------------------------------------------

struct StateFile::Saved {
    std::mutex mutex;                  // one write at a time, whichever thread asks
    std::uint64_t written = 0;         // the count of changes the file holds
    FileStatus last = FileStatus::Ok;

    // Writes a text, unless the file already holds the same changes or newer ones.
    FileStatus write(Files* files, const std::string& path, const std::string& contents, std::uint64_t changes) {
        std::lock_guard<std::mutex> lock(mutex);
        if (changes <= written) return FileStatus::Ok;
        last = safe_write(files, path, Bytes(contents.begin(), contents.end()));
        if (last == FileStatus::Ok) written = changes;
        return last;
    }
};

StateFile::StateFile(Files* files, Clock* clock, Executor* saves, std::string path)
    : files_(files), clock_(clock), saves_(saves), path_(std::move(path)), saved_(std::make_shared<Saved>()) {}

StateFile::~StateFile() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (timer_set_) clock_->cancel(timer_);
    timer_set_ = false;
}

void StateFile::load() {
    Bytes data;
    std::string why;
    const FileStatus status = read_limited(files_, path_, FileKind::State, &data, &why);
    State state;
    bool fault = status == FileStatus::TooLarge;
    std::vector<std::pair<std::string, std::string>> kept;
    if (status == FileStatus::Ok) {
        keep::Lines lines;
        const StateRead read = read_full(data, &lines);
        fault = read.fault;
        state = read.state;
        for (const keep::KeptLine& line : lines.kept) kept.emplace_back(line.key, line.raw);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = state;
    fault_ = fault;
    kept_ = std::move(kept);
}

bool StateFile::had_fault() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return fault_;
}

State StateFile::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void StateFile::set_browser(const std::string& folder, const std::string& entry) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.browser_folder == folder && state_.browser_entry == entry) return;
    state_.browser_folder = folder;
    state_.browser_entry = entry;
    changed();
}

void StateFile::set_current(const std::string& path, int subtune) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.current_path == path && state_.current_subtune == subtune) return;
    state_.current_path = path;
    state_.current_subtune = subtune;
    changed();
}

void StateFile::set_queue(const std::string& kind, const std::string& source, int place) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.queue_kind == kind && state_.queue_source == source && state_.queue_place == place) return;
    state_.queue_kind = kind;
    state_.queue_source = source;
    state_.queue_place = place;
    changed();
}

void StateFile::set_notice_accepted(bool accepted) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.notice_accepted == accepted) return;
    state_.notice_accepted = accepted;
    changed();
}

void StateFile::set_hvsc_complete_release(int release) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (release < 0) release = 0;
    if (state_.hvsc_complete_release == release) return;
    state_.hvsc_complete_release = release;
    changed();
}

void StateFile::set_backlight_saved(int percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (percent < 0) percent = -1;
    if (state_.backlight_saved == percent) return;
    state_.backlight_saved = percent;
    changed();
}

// ---- When it is written ------------------------------------------------------------------------------------------

void StateFile::changed() {
    ++changes_;
    if (timer_set_) return;
    timer_set_ = true;
    timer_ = clock_->call_after(kStateSaveAfterMs, [this] { timer_fired(); });
}

void StateFile::timer_fired() {
    std::string contents;
    std::uint64_t changes = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        timer_set_ = false;
        contents = file_text();
        changes = changes_;
    }
    // The timer fires on the UI thread, which touches no file: the write is the save worker's (SPEC-022).
    Files* files = files_;
    const std::string path = path_;
    std::shared_ptr<Saved> saved = saved_;
    saves_->post([files, path, contents, changes, saved] { saved->write(files, path, contents, changes); });
}

FileStatus StateFile::save_now() {
    std::string contents;
    std::uint64_t changes = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        contents = file_text();
        changes = changes_;
    }
    return saved_->write(files_, path_, contents, changes);
}

// The lines in the order they were found, then the keys the file did not have.
std::string StateFile::file_text() const {
    std::string text;
    std::set<std::string> found;
    for (const auto& line : kept_) {
        if (line.first.empty()) {
            text += line.second + "\n";
        } else {
            found.insert(line.first);
            text += line_of(state_, *row_of(line.first));
        }
    }
    for (const Row& row : kRows) {
        if (found.count(row.key) == 0) text += line_of(state_, row);
    }
    return text;
}

bool StateFile::unsaved() const {
    std::uint64_t changes = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        changes = changes_;
    }
    std::lock_guard<std::mutex> lock(saved_->mutex);
    return changes > saved_->written;
}

FileStatus StateFile::last_save() const {
    std::lock_guard<std::mutex> lock(saved_->mutex);
    return saved_->last;
}

}  // namespace spz
