// SPDX-License-Identifier: GPL-3.0-or-later
// A playlist's file as text (SPEC-170).
//
// Another player may have written the file or changed it, and may read it again. So a line this app does not know is
// not its to drop: it stays with the entry it came before, or at the end of the file when no entry follows. The app's
// own "#SIDTUNE:" line is a comment to every other player.
//
// A line that is no path the app can use is an entry all the same, a missing one (SPEC-173), and is written back as it
// was.
#include "spz/playlist.h"

#include <utility>

#include "playlist_lines.h"

namespace spz {

const char* const kFavouritesName = "Favourites";

using namespace lists_text;
using text::starts_with;

// ---- Reading -----------------------------------------------------------------------------------------------------

namespace {

// The "#" lines since the last entry, which belong to the next one.
struct Pending {
    std::vector<std::string> all;   // as they were; if no entry follows, they are the end of the file
    PlaylistEntry entry;            // what they say of it, and the lines the app does not know
};

// "#EXTINF:235,Rob Hubbard - Commando"; without " - " the text is the title. The last such line counts, whole.
void read_extinf(const std::string& rest, PlaylistEntry* entry) {
    const std::size_t comma = rest.find(',');
    entry->length_s = text::small_number(rest.substr(0, comma), 9);
    entry->author.clear();
    entry->title.clear();
    if (comma == std::string::npos) return;
    const std::string text = rest.substr(comma + 1);
    const std::size_t dash = text.find(" - ");
    if (dash == std::string::npos) {
        entry->title = text;
    } else {
        entry->author = text.substr(0, dash);
        entry->title = text.substr(dash + 3);
    }
}

bool is_md5(const std::string& text) {
    if (text.size() != 32) return false;
    for (const char c : text) {
        if (text::hex_value(c) < 0) return false;
    }
    return true;
}

// "#SIDTUNE:subtune=1 md5=6d01...": words in any order; one that is not understood says nothing.
void read_sidtune(const std::string& rest, Entry* entry) {
    std::size_t at = 0;
    while (at < rest.size()) {
        std::size_t end = rest.find(' ', at);
        if (end == std::string::npos) end = rest.size();
        const std::string word = rest.substr(at, end - at);
        if (starts_with(word, "subtune=")) {
            const int subtune = subtune_number(word.substr(8), 9);
            if (subtune > 0) entry->subtune = subtune;
        } else if (starts_with(word, "md5=") && is_md5(word.substr(4))) {
            entry->md5 = ascii_lower(word.substr(4));
        }
        at = end + 1;
    }
}

void read_comment(const std::string& line, Pending* pending) {
    pending->all.push_back(line);
    if (starts_with(line, "#EXTINF:")) {
        read_extinf(line.substr(8), &pending->entry);
    } else if (starts_with(line, "#SIDTUNE:")) {
        read_sidtune(line.substr(9), &pending->entry.entry);
    } else {
        pending->entry.other_lines.push_back(line);
    }
}

}  // namespace

PlaylistRead read_playlist(const Bytes& file) {
    PlaylistRead result;
    if (file.size() > kPlaylistFileLimit) {
        result.message = "MSG_FILE_TOO_LARGE";
        return result;
    }
    Playlist& list = result.playlist;
    Pending pending;
    bool named = false;
    for (const std::string& raw_line : lists_text::split_lines(file)) {
        if (raw_line.empty()) continue;
        const std::string line = as_utf8(raw_line);
        if (line == "#EXTM3U") continue;
        if (starts_with(line, "#PLAYLIST:")) {   // the first one names the list
            if (!named) list.name = line.substr(10);
            named = true;
            continue;
        }
        if (line[0] == '#') {
            read_comment(line, &pending);
            continue;
        }
        if (list.entries.size() >= kPlaylistEntryLimit) {
            result.message = "MSG_LIST_CUT";
            return result;
        }
        pending.entry.entry.path = line;
        list.entries.push_back(std::move(pending.entry));
        pending = Pending();
    }
    list.last_lines = std::move(pending.all);
    return result;
}

// ---- Writing -----------------------------------------------------------------------------------------------------

static void put_sidtune(const Entry& entry, Bytes* out) {
    const std::string subtune = entry.subtune > 0 ? "subtune=" + std::to_string(entry.subtune) : "";
    const std::string md5 = entry.md5.empty() ? "" : "md5=" + entry.md5;
    if (subtune.empty() && md5.empty()) return;
    put_line("#SIDTUNE:" + subtune + (subtune.empty() || md5.empty() ? "" : " ") + md5, out);
}

Bytes write_playlist(const Playlist& playlist) {
    Bytes out;
    put_head(playlist.name, &out);
    for (const PlaylistEntry& entry : playlist.entries) {
        for (const std::string& line : entry.other_lines) put_line(line, &out);
        if (!entry.title.empty() || entry.length_s >= 0) put_extinf(entry, &out);
        put_sidtune(entry.entry, &out);
        put_line(one_line(entry.entry.path), &out);   // an entry is one line, whatever its text holds
    }
    for (const std::string& line : playlist.last_lines) put_line(line, &out);
    return out;
}

// ---- A playlist's name, and its file's ---------------------------------------------------------------------------

std::string playlist_file_name(const std::string& name) {
    std::string out;
    out.reserve(name.size() + 5);
    for (const char c : name) {
        // A continuation byte of UTF-8: its character has its "_" already.
        if ((static_cast<unsigned char>(c) & 0xC0) == 0x80) continue;
        const bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ||
                          c == '-' || c == '_';
        out += keep ? c : '_';
    }
    return out + ".m3u8";
}

bool is_playlist_name(const std::string& name) {
    if (name.empty() || !is_valid_utf8(name)) return false;
    const std::size_t length = utf8_length(name);
    if (length < 1 || length > kPlaylistNameLimit) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7F) return false;
        // U+0080 to U+009F are control characters too.
        if (c == 0xC2 && i + 1 < name.size()) {
            const unsigned char next = static_cast<unsigned char>(name[i + 1]);
            if (next >= 0x80 && next <= 0x9F) return false;
        }
    }
    return true;
}

}  // namespace spz
