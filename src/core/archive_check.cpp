// SPDX-License-Identifier: GPL-3.0-or-later
// The check of HVSC's archive before anything of it is unpacked (SPEC-149), and the room its files take (SPEC-146).
//
// The archive comes from the network, and 7-Zip would write whatever is in it. So the app reads 7-Zip's own listing
// of it first and refuses the whole archive for one entry that is not a plain file or folder under C64Music. What the
// reader cannot make sense of counts against the entry: a kind it does not know is refused as a special file is, and
// not passed over (FIND-026).
//
// `7z l -slt` prints a block about the archive, a line of ten dashes, then a block for each entry: lines of
// "Key = value", and an empty line after them.
#include "spz/complete_download.h"

#include "hvsc_files.h"

namespace spz {

using namespace hvsc_detail;

namespace {

const char kTopFolder[] = "C64Music";

// ---- What kind of thing an entry is ------------------------------------------------------------------------------

// Whether a word of `7z l -slt`'s Attributes, or the value of a Mode line, is a Unix mode such as
// "-rw-r--r--" or "lrwxrwxrwx": a letter for its kind, then nine of the permissions. The letter may be
// one the reader does not know ("?"); kind_of_mode() says what it means.
bool is_unix_mode(const std::string& word) {
    if (word.size() != 10) return false;
    for (std::size_t i = 1; i < word.size(); ++i) {
        if (std::string("-rwxsStT").find(word[i]) == std::string::npos) return false;
    }
    return true;
}

// What a Unix mode's first letter says the entry is. A kind the reader does not know is refused as a
// special file is (SPEC-149, FIND-026).
void kind_of_mode(char kind, ArchiveEntry* entry) {
    switch (kind) {
        case '-': break;
        case 'd': entry->is_folder = true; break;
        case 'l': entry->is_link = true; break;
        default: entry->is_special = true; break;   // b, c, p, s, and any other
    }
}

// Whether a word is eight hexadecimal digits: 7-Zip writes so the Windows attribute bits it has no letter for.
bool is_hex_word(const std::string& word) {
    return word.size() == 8 && word.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos;
}

std::vector<std::string> split_words(const std::string& text) {
    std::vector<std::string> words;
    std::string word;
    for (const char c : text) {
        if (c == ' ' || c == '\t') {
            if (!word.empty()) words.push_back(word);
            word.clear();
        } else {
            word += c;
        }
    }
    if (!word.empty()) words.push_back(word);
    return words;
}

// An entry's Attributes: a word of Windows letters ("D" a folder; "L" a reparse point, which is how
// Windows keeps a link; "d" a device, "8" a volume), perhaps a word of hexadecimal bits, perhaps a Unix
// mode. Any other word is of a kind the reader does not know, and the entry is refused as special.
void read_attributes(const std::string& value, ArchiveEntry* entry) {
    const std::vector<std::string> words = split_words(value);
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string& word = words[i];
        if (is_unix_mode(word)) {
            kind_of_mode(word[0], entry);
        } else if (i == 0 && word.find_first_not_of("RHS8DAdNTsLCOIEVXPU_") == std::string::npos) {
            if (word.find('D') != std::string::npos) entry->is_folder = true;
            if (word.find('L') != std::string::npos) entry->is_link = true;
            if (word.find_first_of("d8") != std::string::npos) entry->is_special = true;
        } else if (!is_hex_word(word)) {
            entry->is_special = true;
        }
    }
}

// One line of an entry's block, but for its Path. False if a size is not a number.
bool read_entry_line(const std::string& key, const std::string& value, ArchiveEntry* entry) {
    if (key == "Size") return parse_size(value, &entry->size);
    if (key == "Attributes") {
        read_attributes(value, entry);
    } else if (key == "Mode") {
        // How 7-Zip gives the kind of an entry of other formats; a mode it cannot read is not known.
        if (is_unix_mode(value)) kind_of_mode(value[0], entry);
        else if (!value.empty()) entry->is_special = true;
    } else if (key == "Folder") {
        if (value == "+") entry->is_folder = true;
        else if (value != "-" && !value.empty()) entry->is_special = true;
    } else if (key == "Symbolic Link" || key == "Hard Link") {
        if (!value.empty()) entry->is_link = true;
    } else if (key == "Device Major" || key == "Device Minor") {
        if (!value.empty()) entry->is_special = true;
    }
    return true;
}

// ---- The lines of the listing ------------------------------------------------------------------------------------

// The lines of a text, one after another, without their ends. A text that ends in a line's end has one more, empty.
class Lines {
public:
    explicit Lines(const std::string& text) : text_(text) {}

    bool next(std::string* line) {
        if (at_ > text_.size()) return false;
        std::size_t end = text_.find('\n', at_);
        if (end == std::string::npos) end = text_.size();
        *line = text_.substr(at_, end - at_);
        at_ = end + 1;
        if (!line->empty() && line->back() == '\r') line->pop_back();
        return true;
    }

private:
    const std::string& text_;
    std::size_t at_ = 0;
};

// Reads the archive's own block, to the line of dashes. 7-Zip lists other kinds of archive under any name (FIND-026),
// so it must say "Type = 7z", and no other type.
bool read_archive_block(Lines* lines) {
    bool seven_z = false, other_type = false;
    std::string line;
    while (lines->next(&line)) {
        if (line == "----------") return seven_z && !other_type;
        if (line.compare(0, 7, "Type = ") != 0) continue;
        if (line == "Type = 7z") seven_z = true;
        else other_type = true;
    }
    return false;
}

}  // namespace

bool read_7z_listing(const std::string& text, std::vector<ArchiveEntry>* out) {
    out->clear();
    Lines lines(text);
    if (!read_archive_block(&lines)) return false;

    bool open = false;   // an entry's block has begun, with its Path
    ArchiveEntry entry;
    const auto close = [&] {
        if (open) out->push_back(entry);
        entry = ArchiveEntry();
        open = false;
    };
    std::string line;
    while (lines.next(&line)) {
        if (line.empty()) {
            close();
            continue;
        }
        const std::size_t equals = line.find(" =");
        if (equals == std::string::npos) continue;
        const std::string key = line.substr(0, equals);
        std::string value = line.substr(equals + 2);
        if (!value.empty() && value[0] == ' ') value.erase(0, 1);
        if (key == "Path") {
            close();
            if (out->size() > kArchiveMaxEntries) return true;   // enough to refuse it; no need to read on
            open = true;
            entry.path = value;
        } else if (open && !read_entry_line(key, value, &entry)) {
            return false;
        }
    }
    close();
    return true;
}

// ---- Whether the archive is refused ------------------------------------------------------------------------------

namespace {

// What is wrong with where an entry would be written. Every part of its path is looked at, and the first must be the
// one top-level folder; a plain file of that name is not it.
ArchiveFault fault_of_path(const std::string& path, bool is_folder) {
    if (!path.empty() && path[0] == '/') return ArchiveFault::AbsolutePath;
    if (path.find('\\') != std::string::npos) return ArchiveFault::Backslash;
    for (std::size_t start = 0;;) {
        const std::size_t slash = path.find('/', start);
        const bool last = slash == std::string::npos;
        const std::string part = path.substr(start, last ? std::string::npos : slash - start);
        if (part.empty()) return ArchiveFault::EmptyPart;
        if (part == "." || part == "..") return ArchiveFault::DotPart;
        if (start == 0 && (part != kTopFolder || (last && !is_folder))) return ArchiveFault::OutsideTopFolder;
        if (last) return ArchiveFault::None;
        start = slash + 1;
    }
}

}  // namespace

ArchiveFault check_archive(const std::vector<ArchiveEntry>& entries) {
    if (entries.size() > kArchiveMaxEntries) return ArchiveFault::TooManyEntries;
    std::uint64_t total = 0;
    for (const ArchiveEntry& entry : entries) {
        if (entry.size > kArchiveMaxBytes - total) return ArchiveFault::TooLarge;
        total += entry.size;
    }
    for (const ArchiveEntry& entry : entries) {
        const ArchiveFault fault = fault_of_path(entry.path, entry.is_folder);
        if (fault != ArchiveFault::None) return fault;
        if (entry.is_link) return ArchiveFault::Link;
        if (entry.is_special) return ArchiveFault::Special;
    }
    return ArchiveFault::None;
}

// ---- The room its files take -------------------------------------------------------------------------------------
//
// The sizes are the archive's own claim, so the sum stops at the highest number there is and never wraps round to a
// small one.

std::uint64_t room_for_unpacking(std::uint64_t archive_bytes, const std::vector<ArchiveEntry>& entries,
                                 std::uint64_t block_size) {
    if (block_size == 0) block_size = 1;
    std::uint64_t sum = archive_bytes;
    for (const ArchiveEntry& entry : entries) {
        if (entry.is_folder) continue;
        const std::uint64_t blocks = entry.size / block_size + (entry.size % block_size != 0 ? 1 : 0);
        sum = add_saturating(sum, blocks > UINT64_MAX / block_size ? UINT64_MAX : blocks * block_size);
    }
    return add_saturating(add_saturating(sum, sum / 10), 64 * kMiB);
}

}  // namespace spz
