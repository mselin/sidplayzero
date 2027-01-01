// SPDX-License-Identifier: GPL-3.0-or-later
// The lines of a playlist's file (SPEC-170, SPEC-204, SPEC-009).
//
// A list may come from any player and any system, so reading takes every line ending there is, and two things end a
// line early: a zero byte and the length limit. limits.h has a split_lines() too, for the app's own files and HVSC's.
// It takes no CR by itself for a line's end, as an old Macintosh's list needs.
//
// Writing is strict where reading is not: what is written is UTF-8 with a line feed after each line, and no text of a
// tune can break out of its line.
#include "playlist_lines.h"

#include "spz/text.h"

namespace spz::lists_text {

// ---- Reading -----------------------------------------------------------------------------------------------------

std::vector<std::string> split_lines(const Bytes& file) {
    std::vector<std::string> lines;
    std::string line;
    bool ended = false;   // a zero byte or the length limit has ended the line: the rest of it is dropped
    bool any = false;
    for (std::size_t i = 0; i < file.size(); ++i) {
        const char c = static_cast<char>(file[i]);
        if (c == '\n' || c == '\r') {
            lines.push_back(line);
            line.clear();
            ended = false;
            any = false;
            if (c == '\r' && i + 1 < file.size() && file[i + 1] == '\n') ++i;
            continue;
        }
        any = true;
        ended = ended || c == '\0' || line.size() >= kLineLimit;
        if (!ended) line += c;
    }
    if (any) lines.push_back(line);
    return lines;
}

std::string as_utf8(std::string line) {
    if (is_valid_utf8(line)) return line;
    // A line cut at the limit may end inside a character: drop that part first.
    for (std::size_t drop = 1; drop <= 3 && drop < line.size(); ++drop) {
        const std::string shorter = line.substr(0, line.size() - drop);
        if (is_valid_utf8(shorter)) {
            const unsigned char first = static_cast<unsigned char>(line[line.size() - drop]);
            if (first >= 0xC2) return shorter;
            break;
        }
    }
    return latin1_to_utf8(line);
}

int subtune_number(const std::string& text, std::size_t digits) {
    const int number = text::small_number(text, digits);
    return number >= 1 && number <= 256 ? number : 0;
}

// ---- Writing -----------------------------------------------------------------------------------------------------

std::string one_line(std::string text) {
    for (char& c : text) {
        if (c == '\n' || c == '\r' || c == '\0') c = ' ';
    }
    return text;
}

// A name, an author or a title, with a space for each control character (SPEC-009).
static std::string plain(std::string text) {
    for (char& c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F) c = ' ';
    }
    return text;
}

void put_line(const std::string& line, Bytes* out) {
    out->insert(out->end(), line.begin(), line.end());
    out->push_back('\n');
}

void put_head(const std::string& name, Bytes* out) {
    put_line("#EXTM3U", out);
    put_line("#PLAYLIST:" + plain(name), out);
}

void put_extinf(const PlaylistEntry& entry, Bytes* out) {
    const std::string length = std::to_string(entry.length_s < 0 ? -1 : entry.length_s);
    const std::string author = entry.author.empty() ? "" : plain(entry.author) + " - ";
    put_line("#EXTINF:" + length + "," + author + plain(entry.title), out);
}

}  // namespace spz::lists_text
