// SPDX-License-Identifier: GPL-3.0-or-later
// The browser's model (SPEC-043 to SPEC-045, SPEC-095): what the browser screen shows, without the drawing.
//
// The UI thread never waits for the card. A folder is asked of the quick worker, and the answer comes back as a
// message; until then the rows are those kept from the last time, or none. A folder shown from memory is asked about
// all the same, and nothing moves on the screen if it has not changed.
//
// The user may be three folders further when an answer comes. Every request has a number, and an answer to any but
// the latest is dropped. The model itself may be gone by then, with a change of collection root, so a job holds a
// token of its life besides, and looks at that before anything else.
//
// The highlight is remembered by the entry's name and not by its number, since tunes come and go above it.
#include "spz/browser_model.h"

#include <algorithm>
#include <utility>

#include "spz/path_text.h"

namespace spz {

BrowserModel::BrowserModel(Collection* collection, Executor* quick, Executor* ui, Clock* clock)
    : collection_(collection), quick_(quick), ui_(ui), clock_(clock) {}

void BrowserModel::set_listener(BrowserListener* listener) { listener_ = listener; }

void BrowserModel::changed() {
    if (listener_ != nullptr) listener_->browser_changed();
}

// ---- Opening a folder --------------------------------------------------------------------------------------------

void BrowserModel::show(const std::string& folder, const std::string& entry) {
    remember_highlight();
    folder_ = folder.empty() ? "/" : folder;
    wanted_ = entry;
    ++request_;
    if (const FolderListing* k = kept(folder_)) {
        // Shown at once from memory; the quick worker looks whether the folder has changed since.
        rows_ = k->entries;
        loaded_ = true;
        place_highlight(wanted_);
        ask(folder_, true, k->on_device ? k->modified_s : -1, k->modified_ns);
    } else {
        rows_.clear();
        loaded_ = false;
        highlight_ = -1;
        ask(folder_, false, 0, 0);
    }
    changed();
}

namespace {

// What the quick worker finds of a folder.
struct Look {
    bool unchanged = false;   // the folder is as the model has kept it, and `listing` is empty
    FolderListing listing;
};

// `kept_s` and `kept_ns` are the time of the folder when it was kept, -1 and 0 if it was not on the device then.
Look look_at(Collection* collection, const std::string& folder, bool have_kept, std::int64_t kept_s, std::int32_t kept_ns) {
    Look look;
    if (have_kept) {
        std::int64_t s = 0;
        std::int32_t ns = 0;
        const bool on_device = collection->folder_time(folder, &s, &ns);
        look.unchanged = on_device ? (s == kept_s && ns == kept_ns) : kept_s == -1;
    }
    if (!look.unchanged) look.listing = collection->list(folder);
    return look;
}

}  // namespace

void BrowserModel::ask(const std::string& folder, bool have_kept, std::int64_t kept_s, std::int32_t kept_ns) {
    waiting_ = true;
    asked_at_ = clock_->now_ms();
    const std::uint64_t request = request_;
    const Lifetime::Token alive = lifetime_.token();
    // The job on the worker touches nothing of the model: `self` only passes through it, for the message.
    quick_->post([collection = collection_, ui = ui_, self = this, alive, request, folder, have_kept, kept_s, kept_ns] {
        Look look = look_at(collection, folder, have_kept, kept_s, kept_ns);
        ui->post([self, alive, request, look = std::move(look)]() mutable {
            if (alive.alive()) self->arrived(request, std::move(look.listing), look.unchanged);
        });
    });
    if (have_kept) return;
    // One more drawing when "Reading…" is due: note() says it by the clock, and nothing else would ask then.
    clock_->call_after(kReadingAfterMs + 1, [this, alive, request] {
        if (!alive.alive()) return;
        if (request == request_ && waiting_ && !loaded_) changed();
    });
}

void BrowserModel::arrived(std::uint64_t request, FolderListing listing, bool unchanged) {
    if (request != request_) return;
    waiting_ = false;
    if (unchanged) return;
    if (!listing.notice.empty()) {
        forget(listing.folder);
        rows_.clear();
        loaded_ = true;
        highlight_ = -1;
        if (listener_ != nullptr) listener_->browser_notice(listing.notice);
        changed();
        return;
    }
    // A folder shown from memory keeps its highlighted entry when its new rows come.
    std::string wanted = wanted_;
    if (const FolderEntry* entry = highlighted()) wanted = entry->name;
    keep(listing);
    rows_ = std::move(listing.entries);
    loaded_ = true;
    place_highlight(wanted);
    changed();
}

BrowserModel::Opened BrowserModel::open() {
    const FolderEntry* entry = highlighted();
    if (entry == nullptr) return Opened::Nothing;
    if (!entry->is_folder) return Opened::Tune;
    show(path_text::collection_child(folder_, entry->name));
    return Opened::Folder;
}

bool BrowserModel::parent() {
    if (folder_ == "/") return false;
    const std::string name = folder_.substr(folder_.rfind('/') + 1);
    show(path_text::collection_parent(folder_), name);
    return true;
}

// ---- Where the highlight goes ------------------------------------------------------------------------------------

const FolderEntry* BrowserModel::highlighted() const {
    if (!loaded_ || highlight_ < 0 || highlight_ >= static_cast<int>(rows_.size())) return nullptr;
    return &rows_[static_cast<std::size_t>(highlight_)];
}

void BrowserModel::remember_highlight() {
    if (const FolderEntry* entry = highlighted()) last_highlight_[folder_] = entry->name;
}

void BrowserModel::place_highlight(const std::string& wanted) {
    highlight_ = rows_.empty() ? -1 : 0;
    if (rows_.empty()) return;
    auto find = [this](const std::string& name) {
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            if (rows_[i].name == name) return static_cast<int>(i);
        }
        return -1;
    };
    int at = wanted.empty() ? -1 : find(wanted);
    if (at < 0) {
        const auto last = last_highlight_.find(folder_);
        if (last != last_highlight_.end()) at = find(last->second);
    }
    if (at >= 0) highlight_ = at;
}

void BrowserModel::set_rows_on_screen(int rows) { rows_on_screen_ = std::max(1, rows); }

void BrowserModel::move_to(int row) {
    if (count() == 0) return;
    highlight_ = std::clamp(row, 0, count() - 1);
    changed();
}

void BrowserModel::up() { move_to(highlight_ - 1); }
void BrowserModel::down() { move_to(highlight_ + 1); }
void BrowserModel::page_up() { move_to(highlight_ - rows_on_screen_); }
void BrowserModel::page_down() { move_to(highlight_ + rows_on_screen_); }
void BrowserModel::first() { move_to(0); }
void BrowserModel::last() { move_to(count() - 1); }

// ---- What the screen asks ----------------------------------------------------------------------------------------

std::string BrowserModel::folder() const { return folder_; }

ListNote BrowserModel::note() const {
    if (!loaded_) {
        return waiting_ && clock_->now_ms() - asked_at_ > kReadingAfterMs ? ListNote::Reading : ListNote::None;
    }
    return rows_.empty() ? ListNote::Empty : ListNote::None;
}

int BrowserModel::count() const { return loaded_ ? static_cast<int>(rows_.size()) : 0; }

const FolderEntry& BrowserModel::row(int index) const {
    static const FolderEntry none;
    if (index < 0 || index >= static_cast<int>(rows_.size())) return none;
    return rows_[static_cast<std::size_t>(index)];
}

int BrowserModel::highlight() const { return loaded_ ? highlight_ : -1; }

std::string BrowserModel::position() const {
    if (count() == 0) return "0/0";
    return std::to_string(highlight_ + 1) + "/" + std::to_string(count());
}

std::vector<FolderEntry> BrowserModel::tunes() const {
    std::vector<FolderEntry> out;
    if (!loaded_) return out;
    for (const FolderEntry& entry : rows_) {
        if (!entry.is_folder) out.push_back(entry);
    }
    return out;
}

// ---- The folders kept --------------------------------------------------------------------------------------------

const FolderListing* BrowserModel::kept(const std::string& folder) {
    const auto it = std::find_if(kept_.begin(), kept_.end(), [&](const FolderListing& k) { return k.folder == folder; });
    if (it == kept_.end()) return nullptr;
    kept_.splice(kept_.begin(), kept_, it);
    return &kept_.front();
}

void BrowserModel::keep(const FolderListing& listing) {
    forget(listing.folder);
    kept_.push_front(listing);
    while (static_cast<int>(kept_.size()) > kFoldersKept) kept_.pop_back();
}

void BrowserModel::forget(const std::string& folder) {
    kept_.remove_if([&](const FolderListing& k) { return k.folder == folder; });
}

// The folder's own time does not tell: a tune that is written over leaves it as it was.
void BrowserModel::tune_changed(const std::string& path) { forget(path_text::collection_parent(path)); }

}  // namespace spz
