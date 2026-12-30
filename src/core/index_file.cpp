// SPDX-License-Identifier: GPL-3.0-or-later
// The bytes of index.bin (SPEC-160): how the index is kept between two runs.
//
// Reading is strict. The file is the app's own and can be made again at any time, so there is nothing to gain from
// saving part of a damaged one: anything that is not as this build writes it, down to the order of the records,
// refuses the whole. That order is no nicety, since the index finds a record by halving.
//
// The search text is not in the file. It is made again from the fields it comes from, so the file is smaller, and the
// two cannot disagree.
//
// index.bin, all numbers little-endian:
//   8 bytes  "SPZINDEX"
//   u32      format number (Index::kFormat)
//   u32      flags: bit 0, the last build ran to its end
//   u64      size of the song length database; i64 its modification time in seconds
//   u16+n    the collection root
//   u32      number of records, then each record:
//     u8 present, u8 chip model, u8 clock, u8 0; u16 year; u64 size; i64 modification time (s)
//     u16+n path, u16+n title, u16+n author, u16+n released, u8+n MD5 (0 or 32 hexadecimal digits)
// and nothing after the last record. The records are in order of path (SPEC-042).
#include "index_file.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>

#include "spz/collection.h"
#include "spz/paths.h"

namespace spz {

namespace {
const char kMagic[8] = {'S', 'P', 'Z', 'I', 'N', 'D', 'E', 'X'};
const std::size_t kSmallestRecord = 4 + 2 + 8 + 8 + 2 * 4 + 1;   // one whose texts are all empty
}  // namespace

// ---- Writing it --------------------------------------------------------------------------------------------------

namespace {

// Writes into a buffer already of the right size.
struct Writer {
    std::uint8_t* at;
    void number(std::uint64_t v, int width) {
        for (int i = 0; i < width; ++i) *at++ = static_cast<std::uint8_t>(v >> (8 * i));
    }
    void text(std::string_view s, int width, std::size_t most) {
        const std::size_t n = std::min(s.size(), most);
        number(n, width);
        if (n > 0) std::memcpy(at, s.data(), n);
        at += n;
    }
};

// A text longer than its length can say is cut. No path or header line of a tune is.
std::size_t cut16(std::string_view s) { return std::min<std::size_t>(s.size(), 0xFFFF); }

}  // namespace

Bytes write_index(const IndexHeader& header, bool complete, const std::vector<IndexEntry>& records) {
    std::size_t size = sizeof kMagic + 4 + 4 + 8 + 8 + 2 + cut16(header.root) + 4;
    for (const IndexEntry& r : records) {
        size += 4 + 2 + 8 + 8 + 2 + cut16(r.path()) + 2 + cut16(r.title()) + 2 + cut16(r.author()) + 2 +
                cut16(r.released()) + 1 + std::min<std::size_t>(r.md5().size(), 0xFF);
    }
    Bytes out(size);
    Writer w{out.data()};
    std::memcpy(w.at, kMagic, sizeof kMagic);
    w.at += sizeof kMagic;
    w.number(static_cast<std::uint32_t>(header.format), 4);
    w.number(complete ? 1u : 0u, 4);
    w.number(header.database_size, 8);
    w.number(static_cast<std::uint64_t>(header.database_modified_s), 8);
    w.text(header.root, 2, 0xFFFF);
    w.number(records.size(), 4);
    for (const IndexEntry& r : records) {
        w.number(r.present() ? 1 : 0, 1);
        w.number(static_cast<unsigned>(r.model()), 1);
        w.number(static_cast<unsigned>(r.clock()), 1);
        w.number(0, 1);
        w.number(static_cast<unsigned>(std::max(0, std::min(r.year(), 9999))), 2);
        w.number(r.size(), 8);
        w.number(static_cast<std::uint64_t>(r.modified_s()), 8);
        w.text(r.path(), 2, 0xFFFF);
        w.text(r.title(), 2, 0xFFFF);
        w.text(r.author(), 2, 0xFFFF);
        w.text(r.released(), 2, 0xFFFF);
        w.text(r.md5(), 1, 0xFF);
    }
    return out;
}

// ---- Reading it --------------------------------------------------------------------------------------------------

namespace {

// Reads the file's bytes from the front, refusing any read past the end.
struct Reader {
    const Bytes& bytes;
    std::size_t at = 0;
    bool ok = true;

    bool has(std::size_t n) {
        if (!ok || bytes.size() - at < n) ok = false;
        return ok;
    }
    std::uint64_t number(int width) {
        if (!has(static_cast<std::size_t>(width))) return 0;
        std::uint64_t v = 0;
        for (int i = width - 1; i >= 0; --i) v = (v << 8) | bytes[at + static_cast<std::size_t>(i)];
        at += static_cast<std::size_t>(width);
        return v;
    }
    std::string text(int width) {
        const std::size_t n = static_cast<std::size_t>(number(width));
        if (!has(n)) return std::string();
        std::string out(reinterpret_cast<const char*>(bytes.data() + at), n);
        at += n;
        return out;
    }
};

bool is_md5_text(const std::string& md5) {
    if (md5.empty()) return true;
    if (md5.size() != 32) return false;
    return std::all_of(md5.begin(), md5.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool read_one(Reader* in, IndexRecord* r) {
    const std::uint64_t present = in->number(1), model = in->number(1), clock = in->number(1), zero = in->number(1);
    r->year = static_cast<int>(in->number(2));
    r->size = in->number(8);
    r->modified_s = static_cast<std::int64_t>(in->number(8));
    r->path = in->text(2);
    r->title = in->text(2);
    r->author = in->text(2);
    r->released = in->text(2);
    r->md5 = in->text(1);
    if (!in->ok || present > 1 || model > 2 || clock > 2 || zero != 0 || r->year > 9999) return false;
    if (!is_collection_path(r->path) || !is_md5_text(r->md5)) return false;
    r->present = present == 1;
    r->model = static_cast<SidModel>(model);
    r->clock = static_cast<C64Clock>(clock);
    r->search_text = search_text(r->path, r->title, r->author, r->released);
    return true;
}

}  // namespace

bool read_index_file(const Bytes& file, IndexHeader* header, std::vector<IndexEntry>* records, bool* complete) {
    Reader in{file};
    if (!in.has(sizeof kMagic) || std::memcmp(file.data(), kMagic, sizeof kMagic) != 0) return false;
    in.at = sizeof kMagic;
    IndexHeader h;
    h.format = static_cast<int>(in.number(4));
    const std::uint64_t flags = in.number(4);
    h.database_size = in.number(8);
    h.database_modified_s = static_cast<std::int64_t>(in.number(8));
    h.root = in.text(2);
    const std::uint64_t count = in.number(4);
    if (!in.ok || h.format != Index::kFormat || (flags & ~1u) != 0) return false;
    if (count > (file.size() - in.at) / kSmallestRecord) return false;
    std::vector<IndexEntry> out;
    out.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t n = 0; n < count; ++n) {
        IndexRecord r;
        if (!read_one(&in, &r)) return false;
        if (!out.empty() && !path_comes_before(out.back().path(), r.path)) return false;
        out.emplace_back(r);
    }
    if (in.at != file.size()) return false;
    *header = std::move(h);
    *records = std::move(out);
    if (complete != nullptr) *complete = (flags & 1u) != 0;
    return true;
}

bool read_index(const Bytes& file, IndexHeader* header, std::vector<IndexRecord>* records) {
    std::vector<IndexEntry> entries;
    if (!read_index_file(file, header, &entries, nullptr)) return false;
    records->clear();
    records->reserve(entries.size());
    for (const IndexEntry& entry : entries) records->push_back(entry.record());
    return true;
}

}  // namespace spz
