// SPDX-License-Identifier: GPL-3.0-or-later
// Asking the listing (SPEC-142): listing.bin, mapped, and the questions the app has for it. How the file is made is
// in listing_build.cpp, and its layout in listing_file.h.
//
// Two things are true of every read here.
//
// The file may be damaged, and nothing in it is trusted. read_map() makes sure once that the parts fit the file, so
// a record is always inside it. But a record names others by number, and each such number is checked where it is
// followed. A damaged file therefore answers "not found", and at worst says something wrong about a tune.
//
// The file may be replaced while it is read (SPEC-022): a new HVSC release gives a new listing, while a worker is in
// the middle of the old one. So a question takes hold of the map once, by snapshot(), and asks everything of that.
#include "spz/listing.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "listing_file.h"

namespace spz {

using namespace listing_file;

// ---- Reading the records -----------------------------------------------------------------------------------------

namespace {

std::uint32_t get_u16(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8); }
std::uint32_t get_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t get_u64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

}  // namespace

struct Listing::Map : Layout {
    MappedFile file;

    const std::uint8_t* at(std::uint64_t offset) const { return file.data() + offset; }
    const std::uint8_t* tune_record(std::uint32_t t) const { return at(tunes_at + std::uint64_t{kTuneRecord} * t); }
    const std::uint8_t* folder_record(std::uint32_t f) const { return at(folders_at + std::uint64_t{kFolderRecord} * f); }

    // The text at [offset, offset + size), if it is inside the text.
    bool text(std::uint32_t offset, std::uint32_t size, const char** out) const {
        if (static_cast<std::uint64_t>(offset) + size > text_size) return false;
        *out = reinterpret_cast<const char*>(at(text_at + offset));
        return true;
    }
    bool tune_path(std::uint32_t t, std::string* out) const {
        if (t >= tunes) return false;
        const std::uint8_t* record = tune_record(t);
        const char* p;
        if (!text(get_u32(record), get_u16(record + 4), &p)) return false;
        out->assign(p, get_u16(record + 4));
        return true;
    }
    // Which of the lengths are a tune's.
    bool lengths_of(std::uint32_t t, std::uint32_t* first, std::uint32_t* count) const {
        if (t >= tunes) return false;
        *first = get_u32(tune_record(t) + 8);
        *count = get_u32(tune_record(t) + 12);
        return static_cast<std::uint64_t>(*first) + *count <= lengths;
    }
    bool tune(std::uint32_t t, ListedTune* out) const {
        std::uint32_t first, count;
        if (!lengths_of(t, &first, &count)) return false;
        ListedTune tune;
        if (!tune_path(t, &tune.path)) return false;
        const std::uint8_t* record = tune_record(t);
        static const char kHex[] = "0123456789abcdef";
        for (int i = 0; i < 16; ++i) {
            tune.md5 += kHex[record[16 + i] >> 4];
            tune.md5 += kHex[record[16 + i] & 0xF];
        }
        tune.lengths.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) tune.lengths.push_back(number_in(lengths_at, first + i));
        *out = std::move(tune);
        return true;
    }
    // A tune's number of subtunes and the length of its first (0 if it has none), without its path.
    bool tune_lengths(std::uint32_t t, int* subtunes, Millis* first_length) const {
        std::uint32_t first, count;
        if (!lengths_of(t, &first, &count)) return false;
        *subtunes = static_cast<int>(count);
        *first_length = count > 0 ? static_cast<Millis>(number_in(lengths_at, first)) : 0;
        return true;
    }
    bool tune_name(std::uint32_t t, std::string* out) const {
        if (!tune_path(t, out)) return false;
        const std::uint32_t from = get_u16(tune_record(t) + 6);
        if (from > out->size()) return false;
        out->erase(0, from);
        return true;
    }
    bool folder_path(std::uint32_t f, std::string* out) const {
        if (f >= folders) return false;
        const std::uint8_t* record = folder_record(f);
        const char* p;
        if (!text(get_u32(record), get_u32(record + 4), &p)) return false;
        out->assign(p, get_u32(record + 4));
        return true;
    }
    // A number of one of the parts that are nothing but numbers.
    std::uint32_t number_in(std::uint64_t table_at, std::uint32_t place) const { return get_u32(at(table_at + std::uint64_t{4} * place)); }

    // Looks through a table of ids that is sorted by something, for the first whose something is `wanted`.
    // `compare(id, &order)` compares an id's with it, as memcmp does, and is false for an id that cannot be: the
    // file is damaged then. UINT32_MAX if there is none.
    template <typename Compare>
    std::uint32_t find(std::uint64_t table_at, std::uint32_t count, Compare compare) const {
        std::uint32_t low = 0, high = count;
        int order = 0;
        while (low < high) {
            const std::uint32_t middle = low + (high - low) / 2;
            if (!compare(number_in(table_at, middle), &order)) return UINT32_MAX;
            if (order < 0) low = middle + 1;
            else high = middle;
        }
        if (low >= count) return UINT32_MAX;
        const std::uint32_t id = number_in(table_at, low);
        return compare(id, &order) && order == 0 ? id : UINT32_MAX;
    }
    std::uint32_t find_tune(const std::string& path) const {
        std::string probe;
        return find(by_path_at, tunes, [&](std::uint32_t t, int* order) {
            if (!tune_path(t, &probe)) return false;
            *order = probe.compare(path);
            return true;
        });
    }
    std::uint32_t find_folder(const std::string& path) const {
        std::string probe;
        return find(folders_by_path_at, folders, [&](std::uint32_t f, int* order) {
            if (!folder_path(f, &probe)) return false;
            *order = probe.compare(path);
            return true;
        });
    }
    std::uint32_t find_md5(const std::uint8_t wanted[16]) const {
        return find(by_md5_at, tunes, [&](std::uint32_t t, int* order) {
            if (t >= tunes) return false;
            *order = std::memcmp(tune_record(t) + 16, wanted, 16);
            return true;
        });
    }
};

// ---- Opening it, and sharing it between threads ------------------------------------------------------------------

namespace {

// Whether the file whose header is `h` was built from the database that is there now.
bool built_from(const std::uint8_t* h, Files* files, const std::string& database) {
    FileInfo info;
    return files->info(database, &info) == FileStatus::Ok && get_u64(h + 8) == info.size &&
           static_cast<std::int64_t>(get_u64(h + 16)) == info.modified_s &&
           static_cast<std::int32_t>(get_u32(h + 24)) == info.modified_ns;
}

// The map of a listing file; null if it cannot be used.
std::shared_ptr<const Listing::Map> read_map(Files* files, const std::string& listing_file, const std::string& database) {
    auto map = std::make_shared<Listing::Map>();
    if (files->map(listing_file, kListingFileLimit, &map->file) != FileStatus::Ok) return nullptr;
    const std::size_t size = map->file.size();
    const std::uint8_t* h = map->file.data();
    if (size < kHeaderSize || std::memcmp(h, kMagic, sizeof kMagic) != 0) return nullptr;
    if (!database.empty() && !built_from(h, files, database)) return nullptr;
    static_cast<Layout&>(*map) = Layout(get_u32(h + 28), get_u32(h + 32), get_u32(h + 36), get_u32(h + 40), get_u32(h + 44));
    if (map->folders == 0 || map->file_size != size || get_u64(h + 48) != size) return nullptr;
    return map;
}

}  // namespace

bool Listing::open(Files* files, const std::string& listing_file, const std::string& database) {
    // The new map is made aside and put in place in one step: a reader on another thread holds the map it
    // took for as long as it reads, so it never sees one half made or one taken away under it (SPEC-022).
    const std::shared_ptr<const Map> map = read_map(files, listing_file, database);
    std::atomic_store(&map_, map);
    return map != nullptr;
}

Listing::Listing(const Listing& other) : map_(other.snapshot()) {}

Listing& Listing::operator=(const Listing& other) {
    if (this != &other) std::atomic_store(&map_, other.snapshot());
    return *this;
}

std::shared_ptr<const Listing::Map> Listing::snapshot() const { return std::atomic_load(&map_); }

bool Listing::is_open() const { return snapshot() != nullptr; }

int Listing::tune_count() const {
    const std::shared_ptr<const Map> map = snapshot();
    return map ? static_cast<int>(map->tunes) : 0;
}

int Listing::folder_count() const {
    const std::shared_ptr<const Map> map = snapshot();
    return map ? static_cast<int>(map->folders) - 1 : 0;
}

// ---- One tune ----------------------------------------------------------------------------------------------------

bool Listing::by_path(const std::string& path, ListedTune* out) const {
    const std::shared_ptr<const Map> map = snapshot();
    if (!map) return false;
    const std::uint32_t id = map->find_tune(path);
    return id != UINT32_MAX && map->tune(id, out);
}

bool Listing::by_md5(const std::string& md5, ListedTune* out) const {
    const std::shared_ptr<const Map> map = snapshot();
    std::uint8_t wanted[16];
    if (!map || md5.size() != 32 || !md5_bytes(md5.data(), wanted)) return false;
    const std::uint32_t id = map->find_md5(wanted);
    return id != UINT32_MAX && map->tune(id, out);
}

// ---- What a folder holds, and every tune in turn -----------------------------------------------------------------

bool Listing::folder(const std::string& path, std::vector<std::string>* folders, std::vector<std::string>* tunes,
                     std::vector<TuneLengths>* lengths) const {
    const std::shared_ptr<const Map> map = snapshot();
    if (!map) return false;
    const Map& m = *map;
    std::uint32_t id = 0;
    if (path != "/") {
        if (path.empty() || path[0] != '/' || path.back() == '/') return false;
        id = m.find_folder(path);
        if (id == UINT32_MAX) return false;
    }
    const std::uint8_t* record = m.folder_record(id);
    const std::uint32_t first_child = get_u32(record + 8), child_count = get_u32(record + 12);
    const std::uint32_t first_tune = get_u32(record + 16), tune_count = get_u32(record + 20);
    if (static_cast<std::uint64_t>(first_child) + child_count > m.children ||
        static_cast<std::uint64_t>(first_tune) + tune_count > m.tunes) {
        return false;
    }
    // Collected aside, so that a damaged file leaves the caller's lists as they were.
    std::vector<std::string> folder_names, tune_names;
    std::vector<TuneLengths> tune_lengths;
    std::string name;
    for (std::uint32_t i = 0; i < child_count; ++i) {
        if (!m.folder_path(m.number_in(m.children_at, first_child + i), &name)) return false;
        folder_names.push_back(name.substr(name.rfind('/') + 1));
    }
    if (lengths != nullptr) tune_lengths.reserve(tune_count);
    for (std::uint32_t i = 0; i < tune_count; ++i) {
        if (!m.tune_name(first_tune + i, &name)) return false;
        tune_names.push_back(name);
        if (lengths == nullptr) continue;
        TuneLengths shape;
        if (!m.tune_lengths(first_tune + i, &shape.subtunes, &shape.first_ms)) return false;
        tune_lengths.push_back(shape);
    }
    *folders = std::move(folder_names);
    *tunes = std::move(tune_names);
    if (lengths != nullptr) *lengths = std::move(tune_lengths);
    return true;
}

std::vector<ListedTune> Listing::tunes(int first, int count) const {
    std::vector<ListedTune> out;
    const std::shared_ptr<const Map> map = snapshot();
    if (!map || count <= 0) return out;
    const std::int64_t from = std::max(first, 0);
    const std::int64_t to = std::min<std::int64_t>(static_cast<std::int64_t>(first) + count, map->tunes);
    for (std::int64_t t = from; t < to; ++t) {
        ListedTune tune;
        if (!map->tune(static_cast<std::uint32_t>(t), &tune)) break;
        out.push_back(std::move(tune));
    }
    return out;
}

}  // namespace spz
