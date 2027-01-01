// SPDX-License-Identifier: GPL-3.0-or-later
// Finding an entry's tune (SPEC-173).
//
// A playlist outlives the collection it was made in: HVSC moves tunes between releases, and the user moves their own.
// The path is tried first, because it costs one look at the card. The MD5 finds a tune that has moved, and is why it
// is in the playlist's file at all.
//
// resolve() is asked for every row of a list and reads no tune. facts() reads one, and is for the moment an entry is
// added.
#include "spz/playlist_resolve.h"

#include "spz/md5.h"
#include "spz/paths.h"
#include "spz/text.h"
#include "spz/tune.h"

namespace spz {

// ---- A tune outside the collection -------------------------------------------------------------------------------

// "file://" and a full path, as it is, with nothing decoded.
static const std::string kFileScheme = "file://";

static bool is_outside(const std::string& path) { return text::starts_with(path, kFileScheme); }

// The path in the file system of a tune's path in a playlist.
static std::string full_path(const std::string& root, const std::string& path) {
    return is_outside(path) ? path.substr(kFileScheme.size()) : root + path;
}

// ---- Where the tune is -------------------------------------------------------------------------------------------

// A file, or a link to one: not a folder or a device.
static bool is_file(Files* files, const std::string& full) {
    FileInfo info;
    return files->info(full, &info) == FileStatus::Ok && !info.is_folder && !info.is_special;
}

EntryResolver::EntryResolver(Files* files, const std::string& root, const Listing* listing, const OwnTunes* own)
    : files_(files), root_(root), listing_(listing), own_(own) {}

EntryFacts EntryResolver::resolve(const Entry& entry) const {
    EntryFacts facts;
    facts.path = entry.path;
    const std::string full = full_path(root_, entry.path);
    if (is_outside(entry.path)) {   // there or not: nothing else can find it
        const bool usable = text::starts_with(full, "/") && full.find('\0') == std::string::npos;
        if (usable && is_file(files_, full)) facts.found = Found::Present;
        return facts;
    }
    if (!is_collection_path(entry.path)) return facts;
    if (is_file(files_, full)) {
        facts.found = Found::Present;
        return facts;
    }
    if (!entry.md5.empty() && resolve_by_md5(entry.md5, &facts)) return facts;
    ListedTune tune;
    if (is_listed() && listing_->by_path(entry.path, &tune)) facts.found = Found::Absent;
    return facts;
}

// A tune that has moved: in the listing, where it may be absent, or among the user's own, where it is no use without
// its file.
bool EntryResolver::resolve_by_md5(const std::string& md5, EntryFacts* facts) const {
    ListedTune tune;
    if (is_listed() && listing_->by_md5(md5, &tune)) {
        facts->path = tune.path;
        facts->found = is_file(files_, root_ + tune.path) ? Found::Present : Found::Absent;
        return true;
    }
    std::string own_path;
    if (own_ == nullptr || !own_->own_tune_by_md5(md5, &own_path)) return false;
    if (!is_collection_path(own_path) || !is_file(files_, root_ + own_path)) return false;
    facts->path = own_path;
    facts->found = Found::Present;
    return true;
}

bool EntryResolver::is_listed() const { return listing_ != nullptr && listing_->is_open(); }

// ---- What is known of it -----------------------------------------------------------------------------------------

EntryFacts EntryResolver::facts(const Entry& entry) const {
    EntryFacts facts = resolve(entry);
    if (facts.found == Found::Missing) return facts;
    ListedTune tune;
    const bool in_listing = !is_outside(facts.path) && is_listed() && listing_->by_path(facts.path, &tune);

    int subtune = entry.subtune;   // the one whose length is wanted
    if (facts.found == Found::Present) {
        const int default_song = read_header(&facts);
        if (subtune <= 0) subtune = default_song;
    } else {
        facts.md5 = tune.md5;
        // No file to say which subtune is the default: only a tune of one subtune has a known length.
        if (subtune <= 0 && tune.lengths.size() == 1) subtune = 1;
    }
    if (in_listing && subtune >= 1 && static_cast<std::size_t>(subtune) <= tune.lengths.size()) {
        facts.length_ms = tune.lengths[static_cast<std::size_t>(subtune) - 1];
    }
    return facts;
}

// Fills in what the tune's file says, as far as it can be read. Gives its default subtune, 0 if that is not known.
int EntryResolver::read_header(EntryFacts* facts) const {
    Bytes file;
    if (files_->read(full_path(root_, facts->path), kTuneSizeLimit, &file) != FileStatus::Ok) return 0;
    facts->md5 = md5_hex(file);
    TuneInfo info;
    if (!read_tune_info(file, &info)) return 0;
    facts->author = info.author;
    facts->title = info.title;
    return info.default_song;
}

}  // namespace spz
