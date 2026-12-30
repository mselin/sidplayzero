// SPDX-License-Identifier: GPL-3.0-or-later
// The collection (SPEC-040 to SPEC-042, SPEC-046 to SPEC-048): where it is, and what one folder of it shows.
//
// A folder is shown from two sources laid over each other: the files that are on the device, and what HVSC has there
// by the listing. The device comes first. What is there is shown whether HVSC knows it or not, since people keep
// tunes of their own beside it, and a tune that both have is one entry, a present one. The listing adds the rest, as
// absent tunes that can be fetched.
//
// Names are compared byte for byte for that, and letters' case is ignored only in sorting. The file system tells
// "A.sid" from "a.sid", so they are two files and get two entries.
//
// Nothing is kept here. Files come and go under the app, by its own fetches and by other programs, and a second
// memory of them would have to be told each time. The browser model keeps what is worth keeping (SPEC-043).
#include "spz/collection.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <unordered_set>
#include <utility>

#include "spz/md5.h"
#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/safe_file.h"
#include "spz/text.h"
#include "spz/tune.h"

namespace spz {

using path_text::collection_child;
using text::is_tune_name;

// ---- Where the collection is -------------------------------------------------------------------------------------

CollectionRoot find_collection_root(const std::string& hvsc_base, const std::string& setting, const std::string& home) {
    CollectionRoot root;
    std::string chosen;
    if (!hvsc_base.empty()) {   // an empty HVSC_BASE counts as unset (FIND-024)
        chosen = hvsc_base;
        root.from_hvsc_base = true;
    } else if (!setting.empty()) {
        chosen = setting;
    } else {
        chosen = "~/C64Music";
    }
    if (chosen == "~") {
        chosen = home;
    } else if (chosen.size() >= 2 && chosen[0] == '~' && chosen[1] == '/') {
        chosen = home + chosen.substr(1);
    }
    root.path = chosen;
    return root;
}

Collection::Collection(Files* files, std::string root, const Listing* listing)
    : files_(files), root_(std::move(root)), listing_(listing) {}

const std::string& Collection::root() const { return root_; }

bool Collection::listing_open() const { return listing_ != nullptr && listing_->is_open(); }

bool Collection::has_listing() const { return listing_open(); }

std::string Collection::folder_place(const std::string& folder) const {
    std::string place = root_;
    while (place.size() > 1 && place.back() == '/') place.pop_back();
    if (folder != "/" && !folder.empty()) place += folder;
    return place;
}

std::string Collection::file_path(const std::string& folder, const std::string& name) const {
    std::string place = folder_place(folder);
    if (place.empty() || place.back() != '/') place += '/';
    return place + name;
}

bool Collection::folder_time(const std::string& folder, std::int64_t* seconds, std::int32_t* nanoseconds) const {
    *seconds = 0;
    *nanoseconds = 0;
    FileInfo info;
    if (files_->info(folder_place(folder), &info) != FileStatus::Ok) return false;
    *seconds = info.modified_s;
    *nanoseconds = info.modified_ns;
    return true;
}

// ---- The order of names, and how they are shown ------------------------------------------------------------------

namespace {

unsigned char folded(char c) { return static_cast<unsigned char>(text::ascii_lower(c)); }

// <0, 0 or >0 for a[ab, ae) against b[bb, be) in the order of SPEC-042: ASCII letters as lower case
// (FIND-018), the shorter of two that start alike first, and a tie broken by plain bytes.
int compare_names(std::string_view a, std::size_t ab, std::size_t ae, std::string_view b, std::size_t bb,
                  std::size_t be) {
    const std::size_t an = ae - ab, bn = be - bb, n = std::min(an, bn);
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = folded(a[ab + i]), y = folded(b[bb + i]);
        if (x != y) return x < y ? -1 : 1;
    }
    if (an != bn) return an < bn ? -1 : 1;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = static_cast<unsigned char>(a[ab + i]), y = static_cast<unsigned char>(b[bb + i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

}  // namespace

bool name_comes_before(std::string_view a, std::string_view b) {
    return compare_names(a, 0, a.size(), b, 0, b.size()) < 0;
}

bool path_comes_before(std::string_view a, std::string_view b) {
    std::size_t i = a.empty() || a[0] != '/' ? 0 : 1;
    std::size_t j = b.empty() || b[0] != '/' ? 0 : 1;
    for (;;) {
        std::size_t ea = a.find('/', i), eb = b.find('/', j);
        const bool folder_a = ea != std::string_view::npos, folder_b = eb != std::string_view::npos;
        if (!folder_a) ea = a.size();
        if (!folder_b) eb = b.size();
        if (folder_a != folder_b) return folder_a;   // a folder's folders before its tunes
        const int c = compare_names(a, i, ea, b, j, eb);
        if (c != 0) return c < 0;
        if (!folder_a) return false;
        i = ea + 1;
        j = eb + 1;
    }
}

std::string shown_name(const std::string& name) {
    std::string shown;
    shown.reserve(name.size());
    std::size_t i = 0;
    while (i < name.size()) {
        const std::size_t length = text::utf8_char(name, i);
        if (length == 0) {
            shown += '?';
            ++i;
        } else {
            shown.append(name, i, length);
            i += length;
        }
    }
    return shown;
}

// ---- What one folder shows ---------------------------------------------------------------------------------------

namespace {

// What an entry of a folder on the device is to the browser. A link to a folder is hidden, so that no chain of
// links leads round in a circle; a link to a tune is as good as the tune.
enum class Shows { Nothing, Folder, Tune };

Shows shows(const FileInfo& info, bool at_root) {
    if (info.name.empty() || info.name[0] == '.' || info.is_special) return Shows::Nothing;
    if (info.is_folder && !info.is_link) {
        return at_root && info.name == "DOCUMENTS" ? Shows::Nothing : Shows::Folder;
    }
    return is_tune_name(info.name) ? Shows::Tune : Shows::Nothing;
}

struct Entries {
    std::vector<FolderEntry> folders, tunes;
};

FolderEntry named(const std::string& name) {
    FolderEntry entry;
    entry.name = name;
    return entry;
}

void add_folder(const std::string& name, Entries* entries) {
    FolderEntry entry = named(name);
    entry.is_folder = true;
    entries->folders.push_back(std::move(entry));
}

Entries entries_on_device(const std::vector<FileInfo>& found, bool at_root) {
    Entries entries;
    for (const FileInfo& info : found) {
        const Shows what = shows(info, at_root);
        if (what == Shows::Folder) add_folder(info.name, &entries);
        if (what != Shows::Tune) continue;
        FolderEntry entry = named(info.name);
        entry.present = true;
        entries.tunes.push_back(std::move(entry));
    }
    return entries;
}

// Adds what HVSC has in the folder and the device has not.
void add_absent(const Listing& listing, const std::string& folder, Entries* entries) {
    std::vector<std::string> folders, tunes;
    std::vector<TuneLengths> lengths;
    if (!listing.folder(folder, &folders, &tunes, &lengths)) return;
    std::unordered_set<std::string> device_folders, device_tunes;
    for (const FolderEntry& e : entries->folders) device_folders.insert(e.name);
    for (const FolderEntry& e : entries->tunes) device_tunes.insert(e.name);
    for (const std::string& name : folders) {
        if (folder == "/" && name == "DOCUMENTS") continue;
        if (device_folders.count(name) == 0) add_folder(name, entries);
    }
    for (std::size_t i = 0; i < tunes.size(); ++i) {
        if (device_tunes.count(tunes[i]) != 0) continue;
        FolderEntry entry = named(tunes[i]);
        entry.listed = true;
        entry.subtunes = lengths[i].subtunes;
        entry.first_length_ms = lengths[i].first_ms;
        entries->tunes.push_back(std::move(entry));
    }
}

// Sorts the entries, and gives them what follows from their names.
std::vector<FolderEntry> in_order(const std::string& folder, Entries entries) {
    const auto by_name = [](const FolderEntry& a, const FolderEntry& b) { return name_comes_before(a.name, b.name); };
    std::sort(entries.folders.begin(), entries.folders.end(), by_name);
    std::sort(entries.tunes.begin(), entries.tunes.end(), by_name);
    for (FolderEntry& entry : entries.tunes) {
        const std::string path = collection_child(folder, entry.name);
        if (is_collection_path(path)) entry.path = path;
    }
    std::vector<FolderEntry> all = std::move(entries.folders);
    all.insert(all.end(), std::make_move_iterator(entries.tunes.begin()), std::make_move_iterator(entries.tunes.end()));
    for (FolderEntry& entry : all) entry.shown = shown_name(entry.name);
    return all;
}

}  // namespace

FolderListing Collection::list(const std::string& folder) const {
    FolderListing out;
    out.folder = folder;
    const std::string place = folder_place(folder);
    std::vector<FileInfo> found;
    const FileStatus status = files_->list(place, &found);
    if (status == FileStatus::Ok) {
        out.on_device = true;
        // SPEC-132, SPEC-202: what a killed safe write left in the folder goes as the folder is listed. That
        // changes the folder's time, so the time is asked for afterwards.
        for (const FileInfo& info : found) {
            if (!info.is_folder && is_temp_name(info.name)) files_->remove(place + "/" + info.name);
        }
        folder_time(folder, &out.modified_s, &out.modified_ns);
    } else if (status == FileStatus::NotFound) {
        found.clear();   // HVSC may have the folder all the same
    } else {
        out.notice = "MSG_FOLDER_UNREADABLE";
        return out;
    }
    Entries entries = entries_on_device(found, folder == "/");
    if (listing_open()) add_absent(*listing_, folder, &entries);
    out.entries = in_order(folder, std::move(entries));
    return out;
}

bool Collection::has_entries() const {
    std::vector<FileInfo> found;
    if (files_->list(folder_place("/"), &found) != FileStatus::Ok) return false;
    if (listing_open() && listing_->tune_count() > 0) return true;
    return std::any_of(found.begin(), found.end(),
                       [](const FileInfo& info) { return shows(info, true) != Shows::Nothing; });
}

// ---- What the detail line says of a tune -------------------------------------------------------------------------

// Of an absent tune only the listing knows anything. Of a present one the file itself is asked: it may be another
// tune than HVSC has under that name, so its length is looked up by what is in it, not by its path (SPEC-063).
EntryDetail Collection::detail(const std::string& folder, const FolderEntry& entry, Millis default_length_ms) const {
    EntryDetail detail;
    detail.is_folder = entry.is_folder;
    if (entry.is_folder) return detail;
    detail.present = entry.present;
    ListedTune listed;
    if (!entry.present) {
        if (listing_open() && listing_->by_path(collection_child(folder, entry.name), &listed)) {
            detail.subtunes = static_cast<int>(listed.lengths.size());
            if (!listed.lengths.empty()) detail.length_ms = listed.lengths[0];
        }
        return detail;
    }
    detail.length_ms = default_length_ms;
    Bytes bytes;
    if (files_->read(file_path(folder, entry.name), kTuneSizeLimit, &bytes) != FileStatus::Ok) return detail;
    TuneInfo info;
    if (!read_tune_info(bytes, &info)) return detail;
    detail.title = info.title;
    detail.author = info.author;
    detail.subtunes = info.songs;
    if (listing_open() && listing_->by_md5(md5_hex(bytes), &listed)) {
        const std::size_t song = static_cast<std::size_t>(info.default_song);   // from 1, as read_tune_info() gives it
        if (song <= listed.lengths.size()) detail.length_ms = listed.lengths[song - 1];
    }
    return detail;
}

}  // namespace spz
