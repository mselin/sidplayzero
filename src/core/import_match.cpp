// SPDX-License-Identifier: GPL-3.0-or-later
// Matching the paths of an imported file to tunes (SPEC-178).
//
// The path in the file is from another machine, and often from another system. What is the same everywhere is the part
// inside the collection, so the work is to find where that part begins. Each place it may begin gives a form of the
// path, and the first form that finds a tune is right. All of them are tried as they are before any is tried without
// regard to case: two tunes may differ in case alone, and the file may mean either.
//
// Looking a tune up by its exact path is cheap, in the listing and on the card. Without regard to case, or by name
// alone, it takes the whole listing, which is read into memory for it, once for a file and only if a path needs it.
#include "import_match.h"

#include <algorithm>

#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/text.h"

namespace spz {

using text::ascii_lower;

TuneMatcher::TuneMatcher(Files* files, const std::string& root, const Listing* listing)
    : files_(files), root_(root), listing_(listing != nullptr && listing->is_open() ? listing : nullptr) {}

bool TuneMatcher::match(const std::string& text, const std::string& folder_of_file, std::string* path) {
    std::string slashed = text;
    std::replace(slashed.begin(), slashed.end(), '\\', '/');
    for (const bool any_case : {false, true}) {
        for (const std::string& form : forms_of(slashed, folder_of_file, any_case)) {
            if (!is_collection_path(form)) continue;
            if (any_case ? find_in_any_case(form, path) : find_as_it_is(form, path)) return true;
        }
    }
    return find_by_name(path_text::last_part(slashed), path);
}

// ---- The forms of a path -----------------------------------------------------------------------------------------

// In SPEC-178's order. `any_case` is for finding "/C64Music/" and the root in the path; the forms keep their own case.
std::vector<std::string> TuneMatcher::forms_of(const std::string& text, const std::string& folder_of_file,
                                               bool any_case) const {
    const auto seen = [any_case](const std::string& s) { return any_case ? ascii_lower(s) : s; };
    const bool from_root = text::starts_with(text, "/");
    std::vector<std::string> forms;

    const std::string marker = "/C64Music/";
    const std::size_t at = seen(text).find(seen(marker));
    if (at != std::string::npos) forms.push_back(text.substr(at + marker.size() - 1));

    forms.push_back(text);
    if (!from_root) forms.push_back("/" + text);

    const std::string full = from_root ? text : folder_of_file + "/" + text;
    if (text::starts_with(seen(full), seen(root_ + "/"))) forms.push_back(full.substr(root_.size()));
    return forms;
}

// ---- Looking for a tune ------------------------------------------------------------------------------------------

bool TuneMatcher::find_as_it_is(const std::string& form, std::string* path) const {
    ListedTune tune;
    FileInfo info;
    const bool there = (listing_ != nullptr && listing_->by_path(form, &tune)) ||
                       (files_->info(root_ + form, &info) == FileStatus::Ok && !info.is_folder && !info.is_special);
    if (there) *path = form;
    return there;
}

bool TuneMatcher::find_in_any_case(const std::string& form, std::string* path) {
    read_listing();
    const auto found = by_lower_path_.find(ascii_lower(form));
    if (found == by_lower_path_.end()) return find_under_root(form, path);
    *path = found->second;
    return true;
}

// What a folder has under a name without regard to case, the name's own spelling first; null if nothing. A file if
// `file`, else a folder.
static const FileInfo* find_named(const std::vector<FileInfo>& folder, const std::string& name, bool file) {
    const FileInfo* alike = nullptr;
    for (const FileInfo& info : folder) {
        if (info.is_special || info.is_folder == file) continue;
        if (info.name == name) return &info;
        if (alike == nullptr && text::same_ignoring_case(info.name, name)) alike = &info;
    }
    return alike;
}

// One part of the path at a time, from the root down. A part's first match is not taken back if nothing is found below
// it.
bool TuneMatcher::find_under_root(const std::string& form, std::string* path) const {
    std::string real;
    std::size_t end = 0;
    while (end != std::string::npos) {
        const std::size_t at = end + 1;   // past the slash
        end = form.find('/', at);
        const bool last = end == std::string::npos;
        std::vector<FileInfo> folder;
        if (files_->list(root_ + real, &folder) != FileStatus::Ok) return false;
        const FileInfo* part = find_named(folder, form.substr(at, last ? end : end - at), last);
        if (part == nullptr) return false;
        real += "/" + part->name;
    }
    *path = real;
    return true;
}

// The file's name alone says which tune is meant only if one tune has it.
bool TuneMatcher::find_by_name(const std::string& name, std::string* path) {
    read_listing();
    const auto found = by_name_.find(name);
    if (name.empty() || found == by_name_.end()) return false;
    const auto& [how_many, tune] = found->second;
    if (how_many != 1 || !is_collection_path(tune)) return false;
    *path = tune;
    return true;
}

void TuneMatcher::read_listing() {
    if (listing_read_) return;
    listing_read_ = true;
    if (listing_ == nullptr) return;
    const int step = 4096;   // tunes held at once on the way
    const int count = listing_->tune_count();
    for (int first = 0; first < count; first += step) {
        for (const ListedTune& tune : listing_->tunes(first, step)) {
            by_lower_path_.emplace(ascii_lower(tune.path), tune.path);
            auto& [how_many, path] = by_name_[path_text::last_part(tune.path)];
            if (++how_many == 1) path = tune.path;
        }
    }
}

}  // namespace spz
