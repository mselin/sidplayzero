// SPDX-License-Identifier: GPL-3.0-or-later
// Importing another player's playlist (SPEC-175, SPEC-178): the file is read (import_readers.cpp), its paths are
// matched to tunes (import_match.cpp), and a playlist is made of them here.
//
// Every entry of the file becomes an entry of the playlist. One that no tune is found for is kept too, as a missing
// entry with the text the file has, so that the user sees what is lacking and a later release of HVSC may still fill
// it.
#include "spz/importers.h"

#include "import_match.h"
#include "import_readers.h"
#include "playlist_lines.h"
#include "spz/path_text.h"
#include "spz/playlist.h"
#include "spz/text.h"

namespace spz {

Importer::Importer(Files* files, const std::string& root, const std::string& import_folder, const Listing* listing,
                   Playlists* playlists)
    : files_(files), root_(root), import_folder_(import_folder), listing_(listing), playlists_(playlists) {}

std::vector<std::string> Importer::files() const {
    std::vector<std::string> out;
    for (const std::string& folder : {import_folder_, root_}) {
        std::vector<FileInfo> found;
        if (files_->list(folder, &found) != FileStatus::Ok) continue;
        for (const FileInfo& info : found) {
            if (info.is_folder || info.is_special || info.name.empty() || info.name[0] == '.') continue;
            if (is_import_name(info.name)) out.push_back(folder + "/" + info.name);
        }
    }
    return out;
}

bool Importer::match(const std::string& text, const std::string& folder_of_file, std::string* path) const {
    return TuneMatcher(files_, root_, listing_).match(text, folder_of_file, path);
}

// ---- Importing a file --------------------------------------------------------------------------------------------

namespace {

std::string name_without_ending(const std::string& path) {
    const std::string name = path_text::last_part(path);
    const std::size_t dot = name.rfind('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// What the playlist is to be called, before it is known whether that name is free.
std::string wanted_name(const ImportRead& read, const std::string& path) {
    std::string wanted;
    for (const char c : read.name.empty() ? name_without_ending(path) : read.name) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x20 && byte != 0x7F) wanted += c;
    }
    if (!text::is_valid_utf8(wanted)) wanted = text::latin1_to_utf8(wanted);
    if (text::trim(wanted).empty()) wanted = name_without_ending(path);
    if (text::trim(wanted).empty()) wanted = "Imported";
    return wanted;
}

// The entries in the file's order. Those that find no tune go into `not_found` too.
std::vector<PlaylistEntry> matched(const std::vector<ImportLine>& lines, const std::string& folder,
                                   TuneMatcher* matcher, std::vector<std::string>* not_found) {
    std::vector<PlaylistEntry> entries;
    for (const ImportLine& line : lines) {
        PlaylistEntry entry;
        if (matcher->match(line.text, folder, &entry.entry.path)) {
            entry.entry.subtune = line.subtune;
        } else {
            entry.entry.path = lists_text::one_line(line.original);
            not_found->push_back(entry.entry.path);
        }
        entries.push_back(entry);
    }
    return entries;
}

}  // namespace

ImportReport Importer::import_file(const std::string& path) {
    ImportReport report;
    Bytes bytes;
    const FileStatus status = files_->read(path, kPlaylistFileLimit, &bytes);
    if (status != FileStatus::Ok) {
        report.message = status == FileStatus::TooLarge ? "MSG_FILE_TOO_LARGE" : "MSG_IMPORT_NOTHING";
        return report;
    }
    const ImportRead read = read_import(path_text::last_part(path), bytes);
    report.message = read.message;
    if (read.message == "MSG_FILE_TOO_LARGE" || read.message == "MSG_IMPORT_NOTHING") return report;

    const std::size_t slash = path.rfind('/');
    const std::string folder = slash == std::string::npos ? "." : path.substr(0, slash);
    TuneMatcher matcher(files_, root_, listing_);
    const std::vector<PlaylistEntry> entries = matched(read.lines, folder, &matcher, &report.not_found);

    // The store says whether a name is taken. While it is, the next number is tried, the name cut to make room for it.
    const std::string wanted = wanted_name(read, path);
    for (int n = 1; n < 100000; ++n) {
        const std::string added = n == 1 ? std::string() : " " + std::to_string(n);
        const std::string name = text::utf8_prefix(wanted, kPlaylistNameLimit - added.size()) + added;
        const ListsResult made = playlists_->create(name, entries);
        if (made.ok) {
            report.playlist = name;
            report.entries = static_cast<int>(entries.size());
            return report;
        }
        if (made.message != "MSG_NAME_TAKEN") {
            if (report.message.empty()) report.message = made.message;
            return report;
        }
    }
    return report;
}

}  // namespace spz
