// SPDX-License-Identifier: GPL-3.0-or-later
// The search index (SPEC-160, SPEC-161): built, brought up to date, and kept true as tunes come and go.
//
// A build has two steps because the listing is quick to read and the tunes are not. Step one takes every path from
// the listing, and from then on a tune can be found by its path. Step two opens the files that are on the device,
// one by one, for title, author and year, and with the whole of HVSC there are sixty thousand of them. So it can
// stop and go on, and it is only ever done for files that are new or have changed.
//
// Two things shape the code more than that.
//
// Memory (FIND-033). The records of all of HVSC are a large part of what the app holds. They are never there twice: a
// record is packed (IndexEntry), changes are made where the records stand, and the listing is read in parts.
//
// The lock. A search holds it for its whole pass, up to 2 s, and a build may be running meanwhile. So the build
// reads files without it, and takes it only to put a record in or to look at all of them in memory.
//
// The bytes of the file are in index_file.cpp, and the search text in search_text.cpp.
#include "spz/index.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <utility>

#include "index_file.h"
#include "spz/collection.h"
#include "spz/md5.h"
#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/safe_file.h"
#include "spz/text.h"
#include "spz/tune.h"

namespace spz {

using text::is_tune_name;

namespace {

const std::size_t kIndexFileLimit = 256u * 1024 * 1024;
const int kListingBatch = 1024;   // tunes taken from the listing at a time by step one

// A tune of which only the path is known.
IndexRecord absent_record(const std::string& path) {
    IndexRecord r;
    r.path = path;
    r.search_text = search_text(path, "", "", "");
    return r;
}

IndexEntry absent_entry(const std::string& path) { return IndexEntry(absent_record(path)); }

bool entry_comes_before(const IndexEntry& a, const IndexEntry& b) { return path_comes_before(a.path(), b.path()); }

}  // namespace

Index::Index(Files* files, Clock* clock, const Listing* listing, std::string root, std::string index_file)
    : files_(files), clock_(clock), listing_(listing), root_(std::move(root)), index_file_(std::move(index_file)) {}

std::string Index::place(const std::string& path) const {
    std::string base = root_;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    if (path == "/") return base;
    return base + path;
}

bool Index::listed(const std::string& path) const {
    ListedTune tune;
    return listing_ != nullptr && listing_->by_path(path, &tune);
}

IndexHeader Index::present_header() const {
    IndexHeader h;
    h.format = kFormat;
    h.root = root_;
    if (listing_ != nullptr && listing_->is_open()) {
        FileInfo info;
        if (files_->info(place("/DOCUMENTS/Songlengths.md5"), &info) == FileStatus::Ok) {
            h.database_size = info.size;
            h.database_modified_s = info.modified_s;
        }
    }
    return h;
}

// ---- Building the index ------------------------------------------------------------------------------------------

IndexRun Index::build(IndexReason reason, const std::function<bool()>& keep_going) {
    IndexRun run;
    if (!loaded_) load();
    const auto time = [this] { return clock_ ? clock_->now_ms() : 0; };
    const IndexHeader now = present_header();
    bool fits, was_complete;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fits = have_file_ && header_.format == kFormat && header_.root == now.root &&
               header_.database_size == now.database_size && header_.database_modified_s == now.database_modified_s;
        was_complete = complete_;
    }
    if (!fits || reason == IndexReason::User) {
        const Millis began = time();
        step_one(now);
        save();
        was_complete = false;
        run.rebuilt = true;
        run.step_one_ms = time() - began;
    }
    const Millis began = time();
    bool changed = false;
    if (!step_two(keep_going, &changed, &run.tunes_read)) return run;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        complete_ = true;
    }
    percent_ = 100;
    if (changed || !was_complete) save();
    run.step_two_ms = time() - began;
    run.complete = true;
    if (reason == IndexReason::User || reason == IndexReason::AfterSetup) run.notice = "MSG_INDEX_READY";
    return run;
}

// The listing's tunes are taken in parts, so that their paths, MD5s and lengths, some 9 MB for HVSC, are never all
// held beside the old records and the new ones. The copy of the Listing shares its mapping, and so every part comes
// from the same listing, even if listing.bin is opened again meanwhile.
void Index::step_one(const IndexHeader& now) {
    std::vector<IndexEntry> fresh;
    if (listing_ != nullptr) {
        const Listing listing = *listing_;
        const int listed = listing.tune_count();
        fresh.reserve(static_cast<std::size_t>(listed));
        for (int first = 0; first < listed; first += kListingBatch) {
            for (const ListedTune& tune : listing.tunes(first, kListingBatch)) fresh.push_back(absent_entry(tune.path));
        }
        if (!std::is_sorted(fresh.begin(), fresh.end(), entry_comes_before)) std::sort(fresh.begin(), fresh.end(), entry_comes_before);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    header_ = now;
    records_ = std::move(fresh);
    complete_ = false;
    have_file_ = true;
    percent_ = 0;
}

// False if `keep_going` said stop; the file then holds what was read until then. A root that is not there, because
// the card is not in, say, changes nothing: its tunes are not gone.
bool Index::step_two(const std::function<bool()>& keep_going, bool* changed, int* tunes_read) {
    std::vector<OnDevice> device;
    if (!walk("/", true, &device)) return true;
    const int before = count();
    const std::vector<OnDevice> to_read = reconcile(device, [](const std::string&) { return true; });
    *changed = count() != before || !to_read.empty();
    const std::size_t total = to_read.size();
    int since_save = 0;
    std::size_t cursor = 0;
    for (std::size_t start = 0; start < total; start += kBatchFiles) {
        const std::size_t end = std::min(total, start + static_cast<std::size_t>(kBatchFiles));
        for (std::size_t k = start; k < end; ++k) put(read_record(to_read[k]), &cursor);
        *tunes_read += static_cast<int>(end - start);
        since_save += static_cast<int>(end - start);
        percent_ = std::min(99, static_cast<int>(end * 100 / total));
        if (since_save >= kSaveEvery) {
            save();
            since_save = 0;
        }
        if (end == total) break;   // done, so there is nothing to stop, and nothing to pause for
        if (keep_going && !keep_going()) {
            if (since_save > 0) save();
            return false;
        }
        if (playing_) clock_->sleep_ms(kPauseMs);
    }
    return true;
}

// ---- What is on the device, against what the index has -----------------------------------------------------------

// Folder by folder, so that what it finds is in order of path without sorting the whole: a folder's
// folders, each with all it holds, in the order of their names, and then its own tunes.
bool Index::walk(const std::string& folder, bool deep, std::vector<OnDevice>* out) const {
    std::vector<FileInfo> found;
    if (files_->list(place(folder), &found) != FileStatus::Ok) return false;
    std::vector<std::string> folders;
    std::vector<OnDevice> tunes;
    for (FileInfo& info : found) {
        if (info.name.empty() || info.name[0] == '.' || info.is_special) continue;
        std::string path = folder == "/" ? "/" + info.name : folder + "/" + info.name;
        if (info.is_folder && !info.is_link) {
            if (deep && !(folder == "/" && info.name == "DOCUMENTS")) folders.push_back(std::move(path));
        } else if (is_tune_name(info.name) && is_collection_path(path)) {
            tunes.push_back(OnDevice{std::move(path), std::move(info)});
        }
    }
    std::sort(folders.begin(), folders.end(), [](const std::string& a, const std::string& b) { return path_comes_before(a, b); });
    std::sort(tunes.begin(), tunes.end(), [](const OnDevice& a, const OnDevice& b) { return name_comes_before(a.info.name, b.info.name); });
    for (const std::string& path : folders) walk(path, true, out);
    out->insert(out->end(), std::make_move_iterator(tunes.begin()), std::make_move_iterator(tunes.end()));
    return true;
}

// The two are in the same order, so one walk along both finds every difference. In that walk a record that goes is
// only emptied (its path ""), and a tune that is new to the index is only counted: the others are moved afterwards,
// once for all that go and once for all that come.
std::vector<Index::OnDevice> Index::reconcile(const std::vector<OnDevice>& device,
                                              const std::function<bool(const std::string&)>& in_scope) {
    std::vector<OnDevice> to_read;
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t i = 0, j = 0, gone = 0, added = 0;
    const std::size_t R = records_.size(), D = device.size();
    while (i < R || j < D) {
        const bool device_first = j < D && (i == R || path_comes_before(device[j].path, records_[i].path()));
        const bool record_first = !device_first && i < R && (j == D || path_comes_before(records_[i].path(), device[j].path));
        if (device_first) {
            // On the device and not in the index: a record that only has its path until its file is read.
            to_read.push_back(device[j]);
            ++added;
            ++j;
        } else if (record_first) {
            IndexEntry& record = records_[i];
            const std::string path(record.path());
            if (!in_scope(path)) {
                // kept as it is
            } else if (listed(path)) {
                // No longer on the device, and HVSC lists it: absent again (FIND-021).
                if (record.present() || !record.title().empty() || !record.md5().empty()) record = absent_entry(path);
            } else {
                record = IndexEntry();   // no listing has it, and its record goes
                ++gone;
            }
            ++i;
        } else {
            const IndexEntry& record = records_[i];
            const OnDevice& tune = device[j];
            if (!record.present() || record.size() != tune.info.size || record.modified_s() != tune.info.modified_s) {
                to_read.push_back(tune);
            }
            ++i;
            ++j;
        }
    }
    if (gone > 0) {
        records_.erase(std::remove_if(records_.begin(), records_.end(), [](const IndexEntry& r) { return r.path().empty(); }),
                       records_.end());
    }
    if (added > 0) put_in(device, added);
    return to_read;
}

// The records are moved from the end backwards, each once, to where it ends up. Once the place to fill is the place
// of the next record, every new tune is in, and the rest are where they belong.
void Index::put_in(const std::vector<OnDevice>& device, std::size_t added) {
    std::size_t r = records_.size(), d = device.size();
    std::size_t out = r + added;
    records_.reserve(out);
    records_.resize(out);
    while (d > 0 && out > r) {
        const std::string& path = device[d - 1].path;
        const bool in_index = r > 0 && records_[r - 1].path() == path;
        --out;
        if (in_index || (r > 0 && path_comes_before(path, records_[r - 1].path()))) {
            records_[out] = std::move(records_[--r]);
            if (in_index) --d;
        } else {
            records_[out] = absent_entry(path);
            --d;
        }
    }
}

// ---- One record --------------------------------------------------------------------------------------------------

IndexRecord Index::read_record(const OnDevice& tune) const {
    IndexRecord r;
    r.path = tune.path;
    Bytes bytes;
    const FileStatus status = files_->read(place(tune.path), kTuneSizeLimit, &bytes);
    if (status == FileStatus::NotFound) return absent_record(tune.path);
    r.present = true;
    r.size = tune.info.size;
    r.modified_s = tune.info.modified_s;
    if (status == FileStatus::Ok) {
        TuneInfo info;
        if (read_tune_info(bytes, &info)) {
            r.title = info.title;
            r.author = info.author;
            r.released = info.released;
            r.model = info.model;
            r.clock = info.clock;
            r.year = info.year;
        }
        if (!listed(tune.path)) r.md5 = md5_hex(bytes);
    }
    r.search_text = search_text(r.path, r.title, r.author, r.released);
    return r;
}

std::size_t Index::locate(const std::string& path) const {
    return static_cast<std::size_t>(
        std::lower_bound(records_.begin(), records_.end(), path,
                         [](const IndexEntry& r, const std::string& p) { return path_comes_before(r.path(), p); }) -
        records_.begin());
}

void Index::put(const IndexRecord& record, std::size_t* cursor) {
    IndexEntry entry(record);
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t at = records_.size();
    if (cursor != nullptr) {   // records put in order of path are usually just after the last one
        for (std::size_t i = *cursor; i < records_.size() && i < *cursor + 64; ++i) {
            if (records_[i].path() == record.path) {
                at = i;
                break;
            }
        }
    }
    if (at == records_.size()) at = locate(record.path);
    if (cursor != nullptr) *cursor = at + 1;
    if (at < records_.size() && records_[at].path() == record.path) {
        records_[at] = std::move(entry);
    } else {
        records_.insert(records_.begin() + static_cast<std::ptrdiff_t>(at), std::move(entry));
    }
}

// ---- A folder, or a tune, that has changed -----------------------------------------------------------------------

void Index::refresh_folder(const std::string& folder) {
    std::vector<OnDevice> device;
    if (!walk(folder, false, &device)) return;   // a folder that is gone is seen by the next start's step two
    const std::vector<OnDevice> to_read =
        reconcile(device, [&folder](const std::string& path) { return path_text::collection_parent(path) == folder; });
    for (const OnDevice& tune : to_read) put(read_record(tune));
}

void Index::tune_arrived(const std::string& path) {
    if (!is_collection_path(path)) return;
    OnDevice tune;
    tune.path = path;
    if (files_->info(place(path), &tune.info) != FileStatus::Ok || tune.info.is_folder) return;
    put(read_record(tune));
}

// ---- The file ----------------------------------------------------------------------------------------------------

bool Index::load() {
    loaded_ = true;
    Bytes bytes;
    IndexHeader header;
    std::vector<IndexEntry> records;
    bool complete = false;
    const bool ok = files_->read(index_file_, kIndexFileLimit, &bytes) == FileStatus::Ok &&
                    read_index_file(bytes, &header, &records, &complete);
    std::lock_guard<std::mutex> lock(mutex_);
    have_file_ = ok;
    if (ok) {
        header_ = std::move(header);
        records_ = std::move(records);
        complete_ = complete;
    } else {
        header_ = IndexHeader();
        records_.clear();
        complete_ = false;
    }
    percent_ = complete_ ? 100 : 0;
    return ok;
}

bool Index::save() {
    Bytes bytes;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bytes = write_index(header_, complete_, records_);
    }
    return safe_write(files_, index_file_, bytes, FolderFlush::Ignored) == FileStatus::Ok;   // SPEC-132
}

// ---- What others ask ---------------------------------------------------------------------------------------------

void Index::set_playing(bool playing) { playing_ = playing; }

int Index::percent() const { return percent_; }

bool Index::complete() const {
    // Asked on the UI thread every 33 ms by the Search and HVSC screens: it must not wait for a search,
    // which holds mutex_ for up to 2 s (SPEC-022, SPEC-162).
    return complete_.load();
}

IndexHeader Index::header() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return header_;
}

int Index::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(records_.size());
}

std::vector<IndexRecord> Index::records(int first, int count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<IndexRecord> out;
    if (count <= 0) return out;
    const std::size_t from = static_cast<std::size_t>(std::max(first, 0));
    const std::size_t to = std::min(records_.size(), from + static_cast<std::size_t>(count));
    out.reserve(to > from ? to - from : 0);
    for (std::size_t i = from; i < to; ++i) out.push_back(records_[i].record());
    return out;
}

bool Index::find(const std::string& path, IndexRecord* out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::size_t at = locate(path);
    if (at >= records_.size() || records_[at].path() != path) return false;
    *out = records_[at].record();
    return true;
}

// ---- A record, packed --------------------------------------------------------------------------------------------

IndexEntry::IndexEntry(const IndexRecord& record)
    : size_(record.size),
      modified_s_(record.modified_s),
      path_size_(static_cast<std::uint32_t>(record.path.size())),
      search_size_(static_cast<std::uint32_t>(record.search_text.size())),
      title_size_(static_cast<std::uint32_t>(record.title.size())),
      author_size_(static_cast<std::uint32_t>(record.author.size())),
      released_size_(static_cast<std::uint32_t>(record.released.size())),
      md5_size_(static_cast<std::uint8_t>(std::min<std::size_t>(record.md5.size(), 0xFF))),
      model_(static_cast<std::uint8_t>(record.model)),
      clock_(static_cast<std::uint8_t>(record.clock)),
      present_(record.present),
      year_(static_cast<std::uint16_t>(std::max(0, std::min(record.year, 0xFFFF)))) {
    const std::size_t total = std::size_t(path_size_) + search_size_ + title_size_ + author_size_ + released_size_ + md5_size_;
    if (total == 0) return;
    text_.reset(new char[total]);
    char* at = text_.get();
    for (const std::string* part : {&record.path, &record.search_text, &record.title, &record.author, &record.released}) {
        if (!part->empty()) std::memcpy(at, part->data(), part->size());
        at += part->size();
    }
    if (md5_size_ > 0) std::memcpy(at, record.md5.data(), md5_size_);
}

IndexRecord IndexEntry::record() const {
    IndexRecord r;
    r.path = std::string(path());
    r.present = present_;
    r.size = size_;
    r.modified_s = modified_s_;
    r.title = std::string(title());
    r.author = std::string(author());
    r.released = std::string(released());
    r.model = model();
    r.clock = clock();
    r.year = year_;
    r.md5 = std::string(md5());
    r.search_text = std::string(search_text());
    return r;
}

}  // namespace spz
