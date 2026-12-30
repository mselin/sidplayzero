// SPDX-License-Identifier: GPL-3.0-or-later
// Moving an unpacked HVSC into the collection (collection_move.h; SPEC-144, step 7).
//
// The collection may hold files of the user's own, and the app may be ended at any moment. Two things follow. Files
// are renamed one by one, never copied or cleared away first: each rename either has happened or has not, so a run
// taken up again just goes on. And a file is only removed when it is HVSC's beyond doubt: the old release named it,
// and its bytes are still the ones that release had.
//
// The song length file is moved last of all, and the other documents just before it, so that until the tunes are
// there the collection goes on describing itself as the old release.
#include "collection_move.h"

#include <algorithm>

#include "hvsc_files.h"
#include "spz/md5.h"
#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/tune.h"
#include "spz/types.h"

namespace spz::hvsc_detail {

namespace {

const int kListingBatch = 1024;   // the old listing's tunes looked at a time, each batch a copy

bool is_document(const std::string& name) { return name.compare(0, 10, "DOCUMENTS/") == 0; }

bool walk(Files* files, const std::string& folder, const std::string& inside, std::vector<std::string>* out, int* odd) {
    std::vector<FileInfo> entries;
    if (files->list(folder, &entries) != FileStatus::Ok) return false;
    std::sort(entries.begin(), entries.end(), [](const FileInfo& a, const FileInfo& b) { return a.name < b.name; });
    for (const FileInfo& entry : entries) {
        const std::string name = inside.empty() ? entry.name : inside + "/" + entry.name;
        if (entry.is_link || entry.is_special) {
            ++*odd;
        } else if (entry.is_folder) {
            if (!walk(files, folder + "/" + entry.name, name, out, odd)) return false;
        } else {
            out->push_back(name);
        }
    }
    return true;
}

// Whether a file unpacked at `name` is moved into the collection (SPEC-149, FIND-026): a path HVSC's rules allow
// (SPEC-154), or one of HVSC's documents, a file under DOCUMENTS named with the same characters. No part may begin
// with a dot. Anything else stays where it was unpacked, and goes with the staging folder.
bool is_moved(const std::string& name) {
    const std::string path = "/" + name;
    if (path.find("/.") != std::string::npos) return false;
    if (is_hvsc_path(path)) return true;
    if (!is_document(name) || path.size() > 255) return false;
    const char allowed[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-./";
    if (name.find_first_not_of(allowed) != std::string::npos) return false;
    return name.find("//") == std::string::npos && name.back() != '/';
}

int turn_of(const std::string& name) {
    if (name == kSongLengths) return 2;
    return is_document(name) ? 1 : 0;
}

}  // namespace

bool files_under(Files* files, const std::string& folder, std::vector<std::string>* out, int* odd) {
    return walk(files, folder, "", out, odd);
}

bool move_unpacked(Files* files, const std::string& unpacked, const std::string& root) {
    std::vector<std::string> found;
    int odd = 0;   // step 6 has refused them; one that came since is not in `found`, and stays behind
    FileInfo info;
    if (files->info(unpacked, &info) == FileStatus::Ok && !files_under(files, unpacked, &found, &odd)) return false;
    found.erase(std::remove_if(found.begin(), found.end(), [](const std::string& name) { return !is_moved(name); }),
                found.end());
    std::stable_sort(found.begin(), found.end(),
                     [](const std::string& a, const std::string& b) { return turn_of(a) < turn_of(b); });
    for (const std::string& name : found) {
        const std::string to = root + "/" + name;
        if (files->make_folders(path_text::folder_of(to)) != FileStatus::Ok) return false;
        if (files->rename(unpacked + "/" + name, to) != FileStatus::Ok) return false;
    }
    if (!found.empty()) files->sync(root + "/DOCUMENTS");
    return true;
}

bool remove_dropped(Files* files, const Listing& old_listing, const Listing& now, const std::string& root) {
    const int count = old_listing.tune_count();
    for (int first = 0; first < count; first += kListingBatch) {
        for (const ListedTune& tune : old_listing.tunes(first, kListingBatch)) {
            ListedTune listed;
            if (now.by_path(tune.path, &listed)) continue;
            const std::string file = root + tune.path;
            Bytes bytes;
            if (files->read(file, kTuneSizeLimit, &bytes) != FileStatus::Ok) continue;   // absent, or not a tune
            if (md5_hex(bytes) != tune.md5) continue;                                     // the user's own now
            if (files->remove(file) != FileStatus::Ok) return false;
        }
    }
    return true;
}

}  // namespace spz::hvsc_detail
