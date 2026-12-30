// SPDX-License-Identifier: GPL-3.0-or-later
// Building the listing: HVSC's song length database made into listing.bin (SPEC-142, FIND-028).
//
// The work goes in three steps, and nothing is written before the last: the database is read into memory, line by
// line; what was read is judged as a whole, and refused if too much of it made no sense; and the file is laid out
// and written in one go. A database that is refused leaves the listing that was there before.
//
// A line in a hundred may be bad because HVSC is made by people, and one slip of theirs should not take every song
// length away. More than that is another kind of file, or a damaged one.
//
// The tunes are put in the order of SPEC-042 before anything else is made of them. A folder's tunes then stand
// together, and a folder comes before what it holds, so a folder is told by a first tune and a number.
#include "spz/listing.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

#include "listing_file.h"
#include "spz/collection.h"
#include "spz/limits.h"
#include "spz/paths.h"
#include "spz/safe_file.h"

namespace spz {

using namespace listing_file;

// ---- A line of the database --------------------------------------------------------------------------------------

namespace {

struct Parsed {
    std::string path;
    std::uint8_t md5[16];
    std::vector<std::uint32_t> lengths;
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// m:ss, or m:ss followed by a point and one to three digits of a second (HVSC writes 3:55.594, and also
// 0:03.5 and 0:02.70), at most six digits of minutes (SPEC-142, FIND-028).
bool parse_length(const char* p, std::size_t n, std::uint32_t* out) {
    std::size_t i = 0;
    std::uint64_t minutes = 0;
    while (i < n && is_digit(p[i])) {
        if (i >= 6) return false;
        minutes = minutes * 10 + static_cast<std::uint64_t>(p[i] - '0');
        ++i;
    }
    if (i == 0 || i >= n || p[i] != ':') return false;
    ++i;
    if (n - i < 2 || !is_digit(p[i]) || !is_digit(p[i + 1])) return false;
    const int seconds = (p[i] - '0') * 10 + (p[i + 1] - '0');
    if (seconds > 59) return false;
    i += 2;
    std::uint64_t ms = (minutes * 60 + static_cast<std::uint64_t>(seconds)) * 1000;
    if (i < n) {
        const std::size_t digits = n - i - 1;
        if (p[i] != '.' || digits < 1 || digits > 3) return false;
        std::uint64_t part = 0;
        for (std::size_t d = 0; d < 3; ++d) {
            const char c = d < digits ? p[i + 1 + d] : '0';    // ".5" is 500 ms, ".05" is 50 ms
            if (!is_digit(c)) return false;
            part = part * 10 + static_cast<std::uint64_t>(c - '0');
        }
        ms += part;
    }
    if (ms > 0xFFFFFFFFu) return false;
    *out = static_cast<std::uint32_t>(ms);
    return true;
}

// "MD5=length length ...": 32 hexadecimal digits, then at least one length, separated by spaces.
bool parse_md5_line(const std::string& line, Parsed* out) {
    if (line.size() < 34 || line[32] != '=' || !md5_bytes(line.data(), out->md5)) return false;
    out->lengths.clear();
    std::size_t i = 33;
    while (i < line.size()) {
        if (line[i] == ' ' || line[i] == '\t') {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < line.size() && line[end] != ' ' && line[end] != '\t') ++end;
        std::uint32_t ms;
        if (!parse_length(line.data() + i, end - i, &ms)) return false;
        out->lengths.push_back(ms);
        i = end;
    }
    return !out->lengths.empty();
}

// ---- The database as a whole -------------------------------------------------------------------------------------

struct Database {
    std::vector<Parsed> tunes;       // in the order of the file
    std::size_t lines = 0;           // that are not empty
    std::size_t skipped = 0;

    bool believable() const { return !tunes.empty() && skipped * 100 <= lines; }
};

// The line that starts at `*at`, without its end; `*at` moves to the next. SPEC-204 has the limits.
void take_line(const Bytes& data, std::size_t* at, std::string* line) {
    std::size_t end = *at;
    while (end < data.size() && data[end] != '\n') ++end;
    std::size_t cut = end;
    if (cut > *at && data[cut - 1] == '\r') --cut;
    if (cut - *at > kLineLimit) cut = *at + kLineLimit;
    line->assign(reinterpret_cast<const char*>(data.data()) + *at, cut - *at);
    const std::size_t zero = line->find('\0');
    if (zero != std::string::npos) line->resize(zero);
    *at = end + 1;
}

// A tune takes two lines, its path and then its MD5, so what an MD5 line means depends on the line before it. After
// a path that was refused, the MD5 line is passed over in silence: the tune has been counted as skipped already.
Database read_database(const Bytes& data) {
    Database database;
    std::unordered_set<std::string> seen;
    enum class Before { Nothing, Path, RefusedPath } before = Before::Nothing;
    std::string path, line;
    std::size_t at = 0;
    while (at < data.size()) {
        take_line(data, &at, &line);
        if (line.empty()) continue;
        ++database.lines;
        if (database.lines == 1 && line == "[Database]") continue;

        if (line.size() >= 2 && line[0] == ';' && line[1] == ' ') {
            path = line.substr(2);
            before = is_hvsc_path(path) ? Before::Path : Before::RefusedPath;
            if (before == Before::RefusedPath) ++database.skipped;
            continue;
        }
        Parsed tune;
        if (!parse_md5_line(line, &tune)) {
            ++database.skipped;
        } else if (before == Before::Nothing) {
            ++database.skipped;
        } else if (before == Before::Path && seen.insert(path).second) {
            tune.path = path;
            database.tunes.push_back(std::move(tune));
        }
        before = Before::Nothing;
    }
    return database;
}

// ---- The folders, which the database does not name ---------------------------------------------------------------

struct Folder {
    std::string path;                 // "" for the root
    std::vector<std::uint32_t> children;
    std::uint32_t first_tune = 0, tune_count = 0;
};

// The folder a tune or folder path is in: "/A/B.sid" gives "/A", "/A" gives "".
std::string parent_of(const std::string& path) { return path.substr(0, path.rfind('/')); }

std::uint32_t folder_id(const std::string& path, std::vector<Folder>* folders, std::unordered_map<std::string, std::uint32_t>* ids) {
    const auto found = ids->find(path);
    if (found != ids->end()) return found->second;
    const std::uint32_t parent = folder_id(parent_of(path), folders, ids);
    const std::uint32_t id = static_cast<std::uint32_t>(folders->size());
    folders->push_back(Folder{path, {}, 0, 0});
    (*folders)[parent].children.push_back(id);
    (*ids)[path] = id;
    return id;
}

// Each folder where its first tune makes it, the root first.
std::vector<Folder> folders_of(const std::vector<Parsed>& tunes) {
    std::vector<Folder> folders{Folder{"", {}, 0, 0}};
    std::unordered_map<std::string, std::uint32_t> ids{{"", 0}};
    for (std::uint32_t t = 0; t < tunes.size(); ++t) {
        Folder& folder = folders[folder_id(parent_of(tunes[t].path), &folders, &ids)];
        if (folder.tune_count == 0) folder.first_tune = t;
        ++folder.tune_count;   // a folder's tunes come together: its folders, with all they hold, come first
    }
    return folders;
}

// ---- Writing the file --------------------------------------------------------------------------------------------

void put_u16(Bytes* out, std::size_t at, std::uint32_t v) {
    (*out)[at] = static_cast<std::uint8_t>(v);
    (*out)[at + 1] = static_cast<std::uint8_t>(v >> 8);
}
void put_u32(Bytes* out, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) (*out)[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}
void put_u64(Bytes* out, std::size_t at, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) (*out)[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
}


// The file in the making. Text and lengths are added to as the records that name them are written.
class ListingWriter {
public:
    ListingWriter(const std::vector<Parsed>& tunes, const std::vector<Folder>& folders)
        : tunes_(tunes), folders_(folders), layout_(lay_out(tunes, folders)), out_(layout_.file_size, 0) {}

    const Layout& layout() const { return layout_; }

    const Bytes& write(const FileInfo& database) {
        write_header(database);
        for (std::size_t t = 0; t < tunes_.size(); ++t) write_tune(t);
        for (std::size_t f = 0; f < folders_.size(); ++f) write_folder(f);
        write_sorted(layout_.by_path_at, layout_.tunes,
                     [this](std::uint32_t a, std::uint32_t b) { return tunes_[a].path < tunes_[b].path; });
        write_sorted(layout_.folders_by_path_at, layout_.folders,
                     [this](std::uint32_t a, std::uint32_t b) { return folders_[a].path < folders_[b].path; });
        write_sorted(layout_.by_md5_at, layout_.tunes, [this](std::uint32_t a, std::uint32_t b) {
            const int c = std::memcmp(tunes_[a].md5, tunes_[b].md5, 16);
            return c != 0 ? c < 0 : a < b;
        });
        return out_;
    }

private:
    static Layout lay_out(const std::vector<Parsed>& tunes, const std::vector<Folder>& folders) {
        std::size_t lengths = 0, children = 0, text = 0;
        for (const Parsed& tune : tunes) {
            lengths += tune.lengths.size();
            text += tune.path.size();
        }
        for (const Folder& folder : folders) {
            children += folder.children.size();
            text += folder.path.size();
        }
        return Layout(static_cast<std::uint32_t>(tunes.size()), static_cast<std::uint32_t>(folders.size()),
                      static_cast<std::uint32_t>(lengths), static_cast<std::uint32_t>(children),
                      static_cast<std::uint32_t>(text));
    }

    void write_header(const FileInfo& database) {
        std::memcpy(out_.data(), kMagic, sizeof kMagic);
        put_u64(&out_, 8, database.size);
        put_u64(&out_, 16, static_cast<std::uint64_t>(database.modified_s));
        put_u32(&out_, 24, static_cast<std::uint32_t>(database.modified_ns));
        put_u32(&out_, 28, layout_.tunes);
        put_u32(&out_, 32, layout_.folders);
        put_u32(&out_, 36, layout_.lengths);
        put_u32(&out_, 40, layout_.children);
        put_u32(&out_, 44, layout_.text_size);
        put_u64(&out_, 48, layout_.file_size);
    }

    void write_tune(std::size_t t) {
        const Parsed& tune = tunes_[t];
        const std::size_t at = layout_.tunes_at + t * kTuneRecord;
        put_u32(&out_, at, add_text(tune.path));
        put_u16(&out_, at + 4, static_cast<std::uint32_t>(tune.path.size()));
        put_u16(&out_, at + 6, static_cast<std::uint32_t>(tune.path.rfind('/') + 1));
        put_u32(&out_, at + 8, static_cast<std::uint32_t>(length_));
        put_u32(&out_, at + 12, static_cast<std::uint32_t>(tune.lengths.size()));
        std::memcpy(out_.data() + at + 16, tune.md5, 16);
        for (const std::uint32_t ms : tune.lengths) put_u32(&out_, layout_.lengths_at + 4 * length_++, ms);
    }

    void write_folder(std::size_t f) {
        const Folder& folder = folders_[f];
        const std::size_t at = layout_.folders_at + f * kFolderRecord;
        put_u32(&out_, at, add_text(folder.path));
        put_u32(&out_, at + 4, static_cast<std::uint32_t>(folder.path.size()));
        put_u32(&out_, at + 8, static_cast<std::uint32_t>(child_));
        put_u32(&out_, at + 12, static_cast<std::uint32_t>(folder.children.size()));
        put_u32(&out_, at + 16, folder.first_tune);
        put_u32(&out_, at + 20, folder.tune_count);
        for (const std::uint32_t id : folder.children) put_u32(&out_, layout_.children_at + 4 * child_++, id);
    }

    // The numbers 0 to count - 1 as a table, sorted by what they stand for.
    template <typename Before>
    void write_sorted(std::uint64_t table_at, std::uint32_t count, Before before) {
        std::vector<std::uint32_t> order(count);
        std::iota(order.begin(), order.end(), 0u);
        std::sort(order.begin(), order.end(), before);
        for (std::size_t i = 0; i < count; ++i) put_u32(&out_, table_at + 4 * i, order[i]);
    }

    // The place of the text in the text part.
    std::uint32_t add_text(const std::string& text) {
        const std::size_t at = text_;
        std::memcpy(out_.data() + layout_.text_at + at, text.data(), text.size());
        text_ += text.size();
        return static_cast<std::uint32_t>(at);
    }

    const std::vector<Parsed>& tunes_;
    const std::vector<Folder>& folders_;
    const Layout layout_;
    Bytes out_;
    std::size_t text_ = 0, length_ = 0, child_ = 0;   // how much of each part is written
};

}  // namespace

// ---- From the database to the file -------------------------------------------------------------------------------

ListingBuild Listing::build(Files* files, const std::string& database, const std::string& listing_file) {
    ListingBuild result;
    // The size and time are taken before the reading: a database that is replaced meanwhile then differs from what
    // the listing records, and the listing is built again.
    FileInfo info;
    if (files->info(database, &info) != FileStatus::Ok || info.is_folder) return result;
    Bytes data;
    if (files->read(database, kSongLengthsLimit, &data) != FileStatus::Ok) return result;

    Database found = read_database(data);
    result.lines_skipped = static_cast<int>(found.skipped);
    if (!found.believable()) return result;
    std::stable_sort(found.tunes.begin(), found.tunes.end(),
                     [](const Parsed& a, const Parsed& b) { return path_comes_before(a.path, b.path); });
    const std::vector<Folder> folders = folders_of(found.tunes);
    ListingWriter writer(found.tunes, folders);
    result.tunes = static_cast<int>(writer.layout().tunes);
    result.folders = static_cast<int>(writer.layout().folders) - 1;   // the root is not counted
    result.lengths = static_cast<int>(writer.layout().lengths);
    result.ok = safe_write(files, listing_file, writer.write(info)) == FileStatus::Ok;   // SPEC-132
    return result;
}

}  // namespace spz
