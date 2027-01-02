// SPDX-License-Identifier: GPL-3.0-or-later
// The store of the playlists (SPEC-170 to SPEC-173).
//
// All playlists are in memory from load() on, and each has its file. What the user sees and what the card holds never
// differ: a change is made in memory, its file is saved, and if that fails the change is taken back and the user told.
// So each change below is one step with its way back, and nothing else has to remember what is saved.
//
// A playlist whose file has more entries than are read is the exception: saving it would cost the user the rest. It can
// be shown, played and deleted, and no change to it is made (FIND-045).
//
// A playlist is known by its name, which is in the file. The file's own name follows from it, but not the other way
// round, since "Rock/Pop" and "Rock:Pop" would both be "Rock_Pop.m3u8".
#include "spz/playlists.h"

#include <algorithm>
#include <utility>

#include "spz/path_text.h"
#include "spz/safe_file.h"
#include "spz/text.h"

namespace spz {

using text::ascii_lower;
using text::ends_with;
using text::same_ignoring_case;

const char kEnding[] = ".m3u8";

// ---- How an action ended -----------------------------------------------------------------------------------------

static ListsResult failed(const std::string& message = "") { return {false, message, {}}; }

// SPEC-116 has a message for a full card, and none for any other failure to save.
static ListsResult not_saved(FileStatus status) {
    return failed(status == FileStatus::NoSpace ? "MSG_CARD_FULL" : "");
}

static ListsResult done() { return {true, "", {}}; }

// A change to a playlist whose file holds more than was read.
static ListsResult refused_cut() { return failed("MSG_LIST_CUT"); }

// Of the playlist of this name.
static ListsResult about(const std::string& name, ListsResult result) {
    result.about["name"] = name;
    return result;
}

// ---- Reading the folder ------------------------------------------------------------------------------------------

Playlists::Playlists(Files* files, const std::string& folder, const EntryResolver* resolver)
    : files_(files), folder_(folder), resolver_(resolver) {}

void Playlists::load() {
    stored_.clear();
    std::vector<FileInfo> found;
    files_->list(folder_, &found);
    std::sort(found.begin(), found.end(), [](const FileInfo& a, const FileInfo& b) { return a.name < b.name; });
    for (const FileInfo& info : found) {
        if (info.is_folder || info.is_special || info.name.empty() || info.name[0] == '.') continue;
        if (ends_with(ascii_lower(info.name), kEnding)) load_file(info.name);
    }
    if (stored(kFavouritesName) == nullptr) {
        Stored favourites;
        favourites.list.name = kFavouritesName;
        favourites.file = free_file_name(kFavouritesName, nullptr);
        stored_.push_back(favourites);
    }
}

// A file that cannot be read, or whose name is that of a playlist already there, is left alone and is not shown.
void Playlists::load_file(const std::string& file) {
    Bytes bytes;
    if (files_->read(path_of(file), kPlaylistFileLimit, &bytes) != FileStatus::Ok) return;
    PlaylistRead read = read_playlist(bytes);
    if (read.message == "MSG_FILE_TOO_LARGE") return;
    std::string& name = read.playlist.name;
    if (!is_playlist_name(name)) {
        const std::string stem = file.substr(0, file.size() - (sizeof kEnding - 1));
        name = text::utf8_prefix(stem, kPlaylistNameLimit);
    }
    const bool favourites = same_ignoring_case(name, kFavouritesName);
    if (favourites) name = kFavouritesName;
    if (favourites ? stored(name) != nullptr : is_taken(name, nullptr)) return;
    const bool cut = read.message == "MSG_LIST_CUT";
    if (is_playlist_name(name)) stored_.push_back({std::move(read.playlist), file, cut});
}

// ---- Names, and the files' names ---------------------------------------------------------------------------------

const Playlists::Stored* Playlists::stored(const std::string& name) const {
    for (const Stored& each : stored_) {
        if (each.list.name == name) return &each;
    }
    return nullptr;
}

Playlists::Stored* Playlists::stored(const std::string& name) {
    return const_cast<Stored*>(std::as_const(*this).stored(name));
}

std::string Playlists::path_of(const std::string& file) const { return folder_ + "/" + file; }

bool Playlists::is_taken(const std::string& name, const Stored* except) const {
    // Favourites cannot be renamed, so the exception is never Favourites and its name is never free.
    if (same_ignoring_case(name, kFavouritesName)) return true;
    return std::any_of(stored_.begin(), stored_.end(), [&](const Stored& each) {
        return &each != except && same_ignoring_case(each.list.name, name);
    });
}

// Only "it is not there" makes a name free. Any other answer, such as NoAccess, says nothing of what is there, and a
// save over it could cost the user a file.
std::string Playlists::free_file_name(const std::string& name, const Stored* except) const {
    const int kMostFileNumbers = 10000;
    const std::string wanted = playlist_file_name(name);
    const std::string stem = wanted.substr(0, wanted.size() - (sizeof kEnding - 1));
    for (int n = 1; n <= kMostFileNumbers; ++n) {
        const std::string candidate = n == 1 ? wanted : stem + " " + std::to_string(n) + kEnding;
        const bool taken = std::any_of(stored_.begin(), stored_.end(), [&](const Stored& each) {
            return &each != except && same_ignoring_case(each.file, candidate);
        });
        if (taken) continue;
        if (except != nullptr && same_ignoring_case(except->file, candidate)) return candidate;   // its own file
        FileInfo info;
        const FileStatus status = files_->info(path_of(candidate), &info);
        if (status == FileStatus::NotFound) return candidate;
        if (status != FileStatus::Ok) return "";
    }
    return "";
}

// ---- Saving, or taking the change back ---------------------------------------------------------------------------

FileStatus Playlists::save(Stored* changed) {
    // SPEC-173: an entry found by its MD5 at another path is written at that path from now on.
    for (PlaylistEntry& entry : changed->list.entries) {
        if (!entry.entry.md5.empty()) entry.entry.path = path_now(entry.entry);
    }
    // The rename is done: the playlist's file holds the new bytes whatever the flush of the folder says.
    return safe_write(files_, path_of(changed->file), write_playlist(changed->list), FolderFlush::Ignored);
}

ListsResult Playlists::save_or(Stored* changed, const std::function<void()>& take_back) {
    const FileStatus status = save(changed);
    if (status == FileStatus::Ok) return done();
    take_back();
    return not_saved(status);
}

// ---- Making, renaming and deleting a playlist --------------------------------------------------------------------

ListsResult Playlists::create(const std::string& name) { return create(name, std::vector<PlaylistEntry>()); }

ListsResult Playlists::create(const std::string& name, const std::vector<PlaylistEntry>& entries) {
    if (!is_playlist_name(name)) return failed();
    if (is_taken(name, nullptr)) return failed("MSG_NAME_TAKEN");
    const std::string file = free_file_name(name, nullptr);
    if (file.empty()) return failed();
    stored_.push_back({{name, entries, {}}, file, false});
    const ListsResult saved = save_or(&stored_.back(), [this] { stored_.pop_back(); });
    return saved.ok ? about(name, saved) : saved;
}

ListsResult Playlists::rename(const std::string& name, const std::string& new_name) {
    Stored* const renamed = stored(name);
    if (renamed == nullptr || name == kFavouritesName) return failed();
    if (!is_playlist_name(new_name)) return failed();
    if (is_taken(new_name, renamed)) return failed("MSG_NAME_TAKEN");
    if (renamed->cut) return refused_cut();
    const std::string new_file = free_file_name(new_name, renamed);
    if (new_file.empty()) return failed();

    // The new file is written before the old one goes: a kill between the two leaves both, and loses nothing.
    const Stored before = *renamed;
    renamed->list.name = new_name;
    renamed->file = new_file;
    const ListsResult saved = save_or(renamed, [&] { *renamed = before; });
    if (!saved.ok) return saved;
    if (new_file != before.file && !are_one_file(new_file, before.file)) {
        files_->remove(path_of(before.file));
        files_->sync(folder_);
    }
    return about(new_name, saved);
}

// Names that differ only in case are one file on some file systems. They are two if the folder holds both.
bool Playlists::are_one_file(const std::string& a, const std::string& b) const {
    if (!same_ignoring_case(a, b)) return false;
    std::vector<FileInfo> found;
    files_->list(folder_, &found);
    const auto holds = [&found](const std::string& name) {
        return std::any_of(found.begin(), found.end(), [&name](const FileInfo& info) { return info.name == name; });
    };
    return !holds(a) || !holds(b);
}

ListsResult Playlists::remove(const std::string& name) {
    const Stored* removed = stored(name);
    if (removed == nullptr || name == kFavouritesName) return failed();
    const FileStatus status = files_->remove(path_of(removed->file));
    if (status != FileStatus::Ok) return not_saved(status);
    files_->sync(folder_);
    stored_.erase(stored_.begin() + (removed - stored_.data()));
    return done();
}

// ---- Changing what is in one -------------------------------------------------------------------------------------

ListsResult Playlists::add(const std::string& name, const Entry& entry) {
    Stored* const changed = stored(name);
    if (changed == nullptr) return failed();
    std::vector<PlaylistEntry>& entries = changed->list.entries;
    for (const PlaylistEntry& there : entries) {
        if (there.entry == entry) return about(name, failed("MSG_ALREADY_THERE"));
    }
    if (entries.size() >= kPlaylistEntryLimit) return refused_cut();   // full, whether its file holds more or not

    PlaylistEntry added;
    added.entry = entry;
    if (resolver_ != nullptr) {
        const EntryFacts facts = resolver_->facts(entry);
        if (facts.found != Found::Missing) added.entry.path = facts.path;
        if (!facts.md5.empty()) added.entry.md5 = facts.md5;
        added.author = facts.author;
        added.title = facts.title;
        added.length_s = facts.length_ms < 0 ? -1 : static_cast<int>(facts.length_ms / 1000);
    }
    entries.push_back(added);
    ListsResult saved = save_or(changed, [&entries] { entries.pop_back(); });
    if (!saved.ok) return saved;
    saved.message = "MSG_ADDED";
    return about(name, saved);
}

ListsResult Playlists::remove_entry(const std::string& name, std::size_t at) {
    Stored* const changed = stored(name);
    if (changed == nullptr || at >= changed->list.entries.size()) return failed();
    if (changed->cut) return refused_cut();
    std::vector<PlaylistEntry>& entries = changed->list.entries;
    const auto offset = static_cast<std::ptrdiff_t>(at);
    const PlaylistEntry taken = entries[at];
    entries.erase(entries.begin() + offset);
    return save_or(changed, [&] { entries.insert(entries.begin() + offset, taken); });
}

ListsResult Playlists::move_entry(const std::string& name, std::size_t at, int by) {
    Stored* const changed = stored(name);
    if (changed == nullptr || (by != -1 && by != 1) || at >= changed->list.entries.size()) return failed();
    std::vector<PlaylistEntry>& entries = changed->list.entries;
    if (by < 0 ? at == 0 : at + 1 == entries.size()) return done();   // at the end of the list: it stays
    if (changed->cut) return refused_cut();
    const std::size_t other = by < 0 ? at - 1 : at + 1;
    std::swap(entries[at], entries[other]);
    return save_or(changed, [&] { std::swap(entries[at], entries[other]); });
}

// ---- What the screens and the player ask -------------------------------------------------------------------------

std::vector<PlaylistSummary> Playlists::list() const {
    std::vector<PlaylistSummary> rows;
    for (const Stored& each : stored_) {
        rows.push_back({each.list.name, static_cast<int>(each.list.entries.size()), each.list.name == kFavouritesName});
    }
    std::stable_sort(rows.begin(), rows.end(), [](const PlaylistSummary& a, const PlaylistSummary& b) {
        if (a.favourites != b.favourites) return a.favourites;
        return ascii_lower(a.name) < ascii_lower(b.name);
    });
    return rows;
}

const Playlist* Playlists::find(const std::string& name) const {
    const Stored* found = stored(name);
    return found == nullptr ? nullptr : &found->list;
}

std::string Playlists::file_of(const std::string& name) const {
    const Stored* found = stored(name);
    return found == nullptr ? "" : path_of(found->file);
}

std::vector<PlaylistRow> Playlists::rows(const std::string& name) const {
    std::vector<PlaylistRow> out;
    const Playlist* list = find(name);
    if (list == nullptr) return out;
    for (const PlaylistEntry& entry : list->entries) {
        PlaylistRow row;
        row.text = entry.title.empty() ? path_text::last_part(entry.entry.path) : entry.title;
        row.subtune = entry.entry.subtune;
        row.found = resolver_ != nullptr ? resolver_->resolve(entry.entry).found : Found::Missing;
        out.push_back(row);
    }
    return out;
}

std::vector<Entry> Playlists::queue(const std::string& name) const {
    std::vector<Entry> out;
    const Playlist* list = find(name);
    if (list == nullptr) return out;
    for (const PlaylistEntry& entry : list->entries) {
        out.push_back(entry.entry);
        out.back().path = path_now(entry.entry);
    }
    return out;
}

std::string Playlists::path_now(const Entry& entry) const {
    if (resolver_ == nullptr) return entry.path;
    const EntryFacts facts = resolver_->resolve(entry);
    return facts.found == Found::Missing ? entry.path : facts.path;
}

}  // namespace spz
