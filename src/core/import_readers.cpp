// SPDX-License-Identifier: GPL-3.0-or-later
// Reading other players' playlists (SPEC-175, SPEC-176, SPEC-177).
//
// No such file says which player wrote it, and the players disagree on nearly everything. So the readers do not guess
// at the player: each takes off a line whatever any of them is known to add to a tune's path, and leaves the path for
// the matching (import_match.cpp) to make sense of. A line that fits nothing is kept as a path that finds no tune, and
// the user is told of it, rather than dropped here.
#include "import_readers.h"

#include <utility>
#include <vector>

#include "json_names.h"
#include "playlist_lines.h"
#include "spz/importers.h"
#include "spz/playlist.h"
#include "spz/text.h"

namespace spz {

using lists_text::subtune_number;
using text::ascii_lower;
using text::ends_with;
using text::hex_value;
using text::starts_with;
using text::trim;

// ---- What the readers share --------------------------------------------------------------------------------------

namespace {

const std::size_t kSubtuneDigits = 6;   // of a subtune's number, leading zeros and all

ImportRead only_message(const std::string& message) {
    ImportRead read;
    read.message = message;
    return read;
}

// Adds an entry. False when the list is full, and then the rest of the file is not read (SPEC-204).
bool add_line(ImportRead* read, ImportLine line) {
    if (read->lines.size() >= kPlaylistEntryLimit) {
        read->message = "MSG_LIST_CUT";
        return false;
    }
    read->lines.push_back(std::move(line));
    return true;
}

ImportRead finished(ImportRead read) {
    if (read.lines.empty() && read.message.empty()) read.message = "MSG_IMPORT_NOTHING";
    return read;
}

std::string utf8_or_latin1(const std::string& text) {
    return text::is_valid_utf8(text) ? text : text::latin1_to_utf8(text);
}

// A file's lines as UTF-8. One line that is not valid UTF-8 makes the whole file Latin-1: a file has one encoding.
std::vector<std::string> text_lines(const Bytes& file) {
    std::vector<std::string> lines = lists_text::split_lines(file);
    bool utf8 = true;
    for (const std::string& line : lines) utf8 = utf8 && text::is_valid_utf8(line);
    if (!utf8) {
        for (std::string& line : lines) line = text::latin1_to_utf8(line);
    }
    // A byte-order mark at the start is not part of the first line.
    if (!lines.empty() && starts_with(lines[0], "\xEF\xBB\xBF")) lines[0] = lines[0].substr(3);
    return lines;
}

bool all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

}  // namespace

// ---- M3U and M3U8 ------------------------------------------------------------------------------------------------

namespace {

std::string percent_decoded(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int high = hex_value(s[i + 1]), low = hex_value(s[i + 2]);
            if (high >= 0 && low >= 0) {
                out += static_cast<char>(high * 16 + low);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return utf8_or_latin1(out);
}

// The value of "key=N" inside a line such as "#PHOSPHOR:song=8" or "#SIDTUNE:subtune=1 md5=...", where a word begins
// with the key. The first that is a subtune number; 0 if none is.
int number_after(const std::string& line, const std::string& key) {
    for (std::size_t at = line.find(key); at != std::string::npos; at = line.find(key, at + key.size())) {
        if (at > 0 && std::string(" :,;\t").find(line[at - 1]) == std::string::npos) continue;
        const std::size_t begin = at + key.size();
        const std::size_t end = line.find_first_not_of("0123456789", begin);
        const int number = subtune_number(line.substr(begin, end - begin), kSubtuneDigits);
        if (number > 0) return number;
    }
    return 0;
}

// The next three each take one way of giving a subtune off a tune's text, if it is there, and give the number. What has
// the form is taken off even when the number is none a tune can have, and then gives 0.

// "{N}" at the start.
int take_braces(std::string* text) {
    const std::size_t close = text->find('}');
    if (text->empty() || (*text)[0] != '{' || close == std::string::npos) return 0;
    const std::string digits = text->substr(1, close - 1);
    if (!all_digits(digits)) return 0;
    *text = text->substr(close + 1);
    return subtune_number(digits, kSubtuneDigits);
}

// "?N" at the end.
int take_question_mark(std::string* text) {
    const std::size_t mark = text->rfind('?');
    if (mark == std::string::npos) return 0;
    const std::string digits = text->substr(mark + 1);
    if (!all_digits(digits)) return 0;
    *text = text->substr(0, mark);
    return subtune_number(digits, kSubtuneDigits);
}

// "/tune_NNN.sid" at the end, after a name ending in ".sid": MPD shows a tune as a folder of its subtunes.
int take_tune_file(std::string* text) {
    const std::size_t slash = text->rfind('/');
    if (slash == std::string::npos || !ends_with(ascii_lower(text->substr(0, slash)), ".sid")) return 0;
    const std::string last = text->substr(slash + 1);
    if (!starts_with(last, "tune_") || !ends_with(ascii_lower(last), ".sid")) return 0;
    const std::string digits = last.substr(5, last.size() - 9);
    if (!all_digits(digits)) return 0;
    *text = text->substr(0, slash);
    return subtune_number(digits, kSubtuneDigits);
}

// A line that names a tune. The "?N" of an address is taken off before its "%XX" are decoded: a "%3F" is part of the
// name.
ImportLine m3u_line(const std::string& original) {
    std::string text = original;
    const int in_braces = take_braces(&text);
    const bool address = starts_with(text, "file://");
    if (address) text = text.substr(7);
    const int after_mark = take_question_mark(&text);
    if (address) text = percent_decoded(text);
    const int tune_file = take_tune_file(&text);
    return {text, in_braces ? in_braces : after_mark ? after_mark : tune_file, original};
}

}  // namespace

ImportRead read_m3u(const Bytes& file) {
    if (file.size() > kPlaylistFileLimit) return only_message("MSG_FILE_TOO_LARGE");
    ImportRead read;
    int sidtune = 0, phosphor = 0;   // from the "#" lines before a tune, for that tune alone
    bool named = false;
    for (const std::string& original : text_lines(file)) {
        if (starts_with(original, "#PLAYLIST:")) {
            if (!named) read.name = original.substr(10);
            named = true;
        } else if (starts_with(original, "#SIDTUNE:")) {
            sidtune = number_after(original, "subtune=");
        } else if (starts_with(original, "#PHOSPHOR:")) {
            phosphor = number_after(original, "song=");
        }
        if (original.empty() || original[0] == '#') continue;
        ImportLine line = m3u_line(original);
        if (line.text.empty()) continue;
        if (phosphor > 0) line.subtune = phosphor;
        if (sidtune > 0) line.subtune = sidtune;
        sidtune = phosphor = 0;
        if (!add_line(&read, std::move(line))) break;
    }
    return finished(std::move(read));
}

// ---- JSidplay2 ---------------------------------------------------------------------------------------------------

ImportRead read_js2(const Bytes& file) {
    if (file.size() > kPlaylistFileLimit) return only_message("MSG_FILE_TOO_LARGE");
    ImportRead read;
    for (const std::string& original : text_lines(file)) {
        std::string text = trim(original);
        if (starts_with(text, "<HVSC>")) text = text.substr(6);
        if (text.empty()) continue;
        if (!add_line(&read, {text, 0, original})) break;
    }
    return finished(std::move(read));
}

ImportRead read_jsidplay2_json(const Bytes& file) {
    if (file.size() > kPlaylistFileLimit) return only_message("MSG_FILE_TOO_LARGE");
    std::vector<std::string> names;
    if (!read_json_filenames(file, &names)) return only_message("MSG_IMPORT_NOTHING");
    ImportRead read;
    for (const std::string& name : names) {
        const std::string text = utf8_or_latin1(name);
        if (!add_line(&read, {text, 0, text})) break;
    }
    return finished(std::move(read));
}

// ---- Sidplay/w ---------------------------------------------------------------------------------------------------

// Its two formats differ in what begins an entry: a "[1]" section, or a "file=" line. Nobody has to say which one a
// file has: a section begins an entry wherever it stands, and so does "file=".
namespace {

struct SplFile {
    std::string base;   // the last BaseDir=, which goes for every entry, also those before it
    std::vector<std::pair<std::string, int>> items;   // each entry's file name, "" if it has none, and its subtune
};

SplFile read_spl_items(const std::vector<std::string>& lines, std::size_t first) {
    const std::size_t enough = kPlaylistEntryLimit + 1;   // one more than a list holds shows that it is cut
    SplFile spl;
    auto& items = spl.items;
    bool in_section = false;   // whose Filename= is its entry's; outside one, each Filename= begins an entry
    for (std::size_t i = first; i < lines.size(); ++i) {
        const std::string line = trim(lines[i]);
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            items.emplace_back("", 0);
            in_section = true;
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = ascii_lower(trim(line.substr(0, equals)));
        const std::string value = trim(line.substr(equals + 1));
        if (key == "basedir") {
            spl.base = value;
        } else if (key == "file") {
            if (items.size() >= enough) break;
            items.emplace_back(value, 0);
            in_section = false;
        } else if (key == "filename") {
            if (!in_section) items.emplace_back("", 0);
            items.back().first = value;
        } else if ((key == "subsong" || key == "subtune") && !items.empty()) {
            items.back().second = subtune_number(value, kSubtuneDigits);
        }
        if (items.size() > enough) break;
    }
    return spl;
}

// Whether a name from a Sidplay/w file is a full path: from a root, or after a drive letter.
bool is_full_path(const std::string& s) {
    if (s.empty()) return false;
    if (s[0] == '/' || s[0] == '\\') return true;
    return s.size() >= 2 && s[1] == ':' && ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z'));
}

// The base folder in front of a name, with a separator of the kind the folder has.
std::string with_base(const std::string& base, const std::string& name) {
    if (base.empty() || is_full_path(name)) return name;
    if (base.back() == '\\' || base.back() == '/') return base + name;
    return base + (base.find('\\') != std::string::npos ? "\\" : "/") + name;
}

}  // namespace

ImportRead read_spl(const Bytes& file) {
    if (file.size() > kPlaylistFileLimit) return only_message("MSG_FILE_TOO_LARGE");
    const std::vector<std::string> lines = text_lines(file);
    std::size_t first = 0;
    while (first < lines.size() && trim(lines[first]).empty()) ++first;
    if (first >= lines.size() || ascii_lower(trim(lines[first])) != "[sidplay/windows playlist]") {
        return only_message("MSG_IMPORT_NOTHING");
    }
    const SplFile spl = read_spl_items(lines, first + 1);
    ImportRead read;
    for (const auto& [name, subtune] : spl.items) {
        if (name.empty()) continue;
        if (!add_line(&read, {with_base(spl.base, name), subtune, name})) break;
    }
    return finished(std::move(read));
}

// ---- The reader for a file's name --------------------------------------------------------------------------------

namespace {

struct Reader {
    const char* ending;
    bool built;
    ImportRead (*read)(const Bytes&);
};

const Reader kReaders[] = {
    {".m3u", true, read_m3u},
    {".m3u8", true, read_m3u},
    {".js2", SPZ_PART_IMPORT_MORE != 0, read_js2},
    {".json", SPZ_PART_IMPORT_MORE != 0, read_jsidplay2_json},
    {".spl", SPZ_PART_IMPORT_MORE != 0, read_spl},
};

const Reader* reader_for(const std::string& name) {
    for (const Reader& reader : kReaders) {
        if (ends_with(ascii_lower(name), reader.ending)) return &reader;
    }
    return nullptr;
}

}  // namespace

ImportRead read_import(const std::string& file_name, const Bytes& file) {
    const Reader* reader = reader_for(file_name);
    return reader != nullptr && reader->built ? reader->read(file) : only_message("MSG_IMPORT_NOTHING");
}

bool is_import_name(const std::string& name) {
    const Reader* reader = reader_for(name);
    return reader != nullptr && name.size() > std::string(reader->ending).size();
}

}  // namespace spz
