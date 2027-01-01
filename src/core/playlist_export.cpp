// SPDX-License-Identifier: GPL-3.0-or-later
// "Export" (SPEC-179): a playlist for other players.
//
// Not a copy of the playlist's file. Another player would not read the "#SIDTUNE:" line, so the subtune goes where
// several of them look for it, as "?N" after the path, and the importer here reads it there too (SPEC-175). The lines
// kept from elsewhere and the MD5s are left out.
#include "spz/playlist_export.h"

#include "playlist_lines.h"
#include "spz/playlist.h"
#include "spz/safe_file.h"

namespace spz {

Bytes exported_playlist(const Playlist& playlist) {
    Bytes out;
    lists_text::put_head(playlist.name, &out);
    for (const PlaylistEntry& entry : playlist.entries) {
        if (!entry.title.empty()) lists_text::put_extinf(entry, &out);
        const int subtune = entry.entry.subtune;
        lists_text::put_line(entry.entry.path + (subtune > 0 ? "?" + std::to_string(subtune) : ""), &out);
    }
    return out;
}

ListsResult export_playlist(Files* files, const Playlists& playlists, const std::string& name,
                            const std::string& export_folder) {
    ListsResult result;
    const Playlist* playlist = playlists.find(name);
    if (playlist == nullptr) return result;
    const std::string path = export_folder + "/" + playlist_file_name(name);
    const FileStatus status = safe_write(files, path, exported_playlist(*playlist), FolderFlush::Ignored);
    if (status != FileStatus::Ok) {
        if (status == FileStatus::NoSpace) result.message = "MSG_CARD_FULL";
        return result;
    }
    result.ok = true;
    result.message = "MSG_EXPORTED";
    result.about["path"] = path;
    return result;
}

}  // namespace spz
