// SPDX-License-Identifier: GPL-3.0-or-later
// The complete download (SPEC-144), and when it is offered (SPEC-145).
//
// The job has two halves, and the border between them is what this file is about. Up to step 6 everything happens
// beside the collection, in the cache and the staging folder; a failure or a stop clears that away, and the collection
// is as it was. From step 7 on the collection itself changes, and there is no way back, only forward: the job can no
// longer be stopped, and a failure keeps the marker, the staging folder and listing.old, from which the move is taken
// up again, by "Finish the download" or at the next start. So the job has two ways to fail, fail_early() and
// fail_late().
//
// listing.old is the listing from before the move. Once files are being renamed it is the only thing that still says
// which files were HVSC's, so it is written before the first rename and is never written again by a run taken up.
//
// The work is done on the long worker, and the player and the notices belong to the UI thread; the job crosses over
// where it needs them. The check of the archive is in archive_check.cpp, the marker in install_marker.cpp, and the
// move itself in collection_move.cpp.
#include "spz/complete_download.h"

#include <atomic>
#include <utility>

#include "collection_move.h"
#include "hvsc_files.h"
#include "install_marker.h"
#include "spz/download_resume.h"
#include "spz/listing.h"
#include "spz/path_text.h"
#include "spz/safe_file.h"
#include "spz/types.h"

namespace spz {

using namespace hvsc_detail;

// ---- Whether it is offered ---------------------------------------------------------------------------------------

DownloadOffer download_offer(const HvscStatus& status, Files* files, Unpacker* unpacker, Memory* memory,
                             const std::string& root) {
    DownloadOffer offer;
    offer.memory_mib = add_saturating(memory->available_mib(), memory->swap_free_mib());
    offer.unpacker = unpacker->available();
    std::uint64_t free_bytes = 0;
    if (files->free_bytes(root, &free_bytes) != FileStatus::Ok) free_bytes = 0;
    offer.free_mib = free_bytes / kMiB;
    offer.can_write = files->can_write(path_text::folder_of(root));
    if (!status.set_up || status.release == 0) return offer;
    if (!offer.unpacker) {
        offer.text = "MSG_NEED_7ZIP";
    } else if (offer.memory_mib < kUnpackMemoryMib) {
        offer.text = "MSG_NEED_MEMORY";
        offer.about = words("n", offer.memory_mib);
    } else if (free_bytes < kDownloadRoomBytes) {
        offer.text = "MSG_NEED_ROOM";
        offer.about = {{"n", std::to_string(kDownloadRoomBytes / kMiB)}, {"m", std::to_string(offer.free_mib)}};
    } else if (!offer.can_write) {
        offer.text = "MSG_NEED_WRITE";
    } else {
        offer.offered = true;
    }
    return offer;
}

// ---- What the job knows, and where its files are -----------------------------------------------------------------

namespace {

// The archive's address, with the release's number wherever the setting has {release} (SPEC-144).
std::string with_release(std::string url, int release) {
    const std::string hole = "{release}", number = std::to_string(release);
    for (std::size_t at = url.find(hole); at != std::string::npos; at = url.find(hole, at + number.size())) {
        url.replace(at, hole.size(), number);
    }
    return url;
}

// Every archive of HVSC's in the cache, partial or whole.
void discard_archives(Files* files, const std::string& cache) {
    std::vector<FileInfo> cached;
    if (files->list(cache, &cached) != FileStatus::Ok) return;
    const std::string part = kPartEnding, ending = ".7z" + part;
    for (const FileInfo& entry : cached) {
        const std::string& name = entry.name;
        if (name.size() > ending.size() && name.compare(name.size() - ending.size(), ending.size(), ending) == 0) {
            discard_partial(files, cache, name.substr(0, name.size() - part.size()));
        }
    }
}

}  // namespace

struct CompleteDownload::Impl {
    using About = std::map<std::string, std::string>;

    CompleteDownloadParts p;
    std::atomic<bool> unfinished{false};
    std::atomic<bool> switched_off{false};   // the player was switched off for the running job
    std::string archive;                     // the archive's name in the cache, for the running job
    std::atomic<int> wanted{0};              // the release start() was given; 0: the one HVSC is set up with
    std::atomic<int> release{0};             // the release the running job takes

    // Beside the root, so that it is on the same file system and a file can be moved by a rename.
    std::string staging() const {
        const std::string parent = path_text::folder_of(p.root);
        return (parent == "/" ? "" : parent) + "/" + ".sidplayzero-staging";
    }
    std::string database() const { return p.root + "/" + kSongLengths; }
    std::string listing_file() const { return p.cache + "/listing.bin"; }
    std::string listing_old() const { return p.cache + "/listing.old"; }
    std::string listing_check() const { return p.cache + "/listing.check"; }
    bool stopped() const { return p.jobs->stop_asked(); }

    std::string unpacked() const { return staging() + "/C64Music"; }

    // Writes the marker and shows the step. False if the marker could not be written, and is still the one before.
    bool mark(int step) {
        Marker marker;
        marker.step = step;
        marker.archive = archive;
        marker.release = release;
        const bool written = write_marker(p.files, p.cache, marker);
        p.jobs->progress(step, 0, 0);
        return written;
    }

    // The job, in the order it runs: each part starts the next.
    void check_first();
    void download_and_unpack(const std::string& url);
    bool archive_fits(const std::string& archive_file, std::vector<ArchiveEntry>* entries);
    bool unpack(const std::string& archive_file, const std::vector<ArchiveEntry>& entries);
    bool unpacked_is_sound();
    void take_up_again(const Marker& marker);
    void move_and_finish(bool again);
    bool move_into_place(bool again);
    bool clean_up();
    int release_now_complete();

    // Its ends.
    void clear_away();
    void fail_early(int step, const std::string& notice = "", const About& about = {});
    void fail_late(int step);
    void end_failed(int step, const std::string& notice, const About& about);
    void end_done(int complete);
};

// ---- Steps 1 to 6: beside the collection -------------------------------------------------------------------------

void CompleteDownload::Impl::check_first() {
    p.jobs->progress(2, 0, 0);
    Listing listing;
    listing.open(p.files, listing_file(), database());
    const HvscStatus status = hvsc_status(p.files, listing, p.root);
    if (!status.set_up || status.release == 0) return fail_early(1);

    release = wanted > 0 ? wanted.load() : status.release;
    const std::string url = with_release(p.settings.get().url_archive, release);
    archive = archive_name(url);
    mark(2);
    const DownloadOffer offer = download_offer(status, p.files, p.unpacker, p.memory, p.root);
    if (!offer.offered) {
        if (offer.text == "MSG_NEED_ROOM") return fail_early(2, "MSG_NEED_ROOM", offer.about);
        return fail_early(2);
    }
    if (stopped()) return fail_early(2);
    // Step 2 ends with the player stopped; the download follows once it is.
    p.ui->post([this, url] {
        if (p.play) p.play->playing_off();
        switched_off = true;
        p.long_worker->post([this, url] { download_and_unpack(url); });
    });
}

void CompleteDownload::Impl::download_and_unpack(const std::string& url) {
    if (stopped()) return fail_early(2);

    mark(3);
    const HttpResult result = download_resumable(p.files, p.http, url, p.cache, archive, kArchiveLimitBytes,
                                                 [this](std::uint64_t done, std::uint64_t total) {
                                                     p.jobs->progress(3, done, total);
                                                     return !stopped();
                                                 });
    if (result.failure != HttpFailure::None || stopped()) return fail_early(3);

    const std::string archive_file = p.cache + "/" + archive + kPartEnding;
    std::vector<ArchiveEntry> entries;
    if (!archive_fits(archive_file, &entries)) return;
    if (!unpack(archive_file, entries)) return fail_early(5);
    if (!unpacked_is_sound()) return fail_early(6);

    // A stop that came just before the door closed still counts.
    p.jobs->no_stopping();
    if (stopped()) return fail_early(6);
    move_and_finish(false);
}

// Step 4. When it says no, it has already ended the job: the want of room has a notice of its own.
bool CompleteDownload::Impl::archive_fits(const std::string& archive_file, std::vector<ArchiveEntry>* entries) {
    mark(4);
    FileInfo info;
    if (!p.unpacker->list(archive_file, entries) || stopped() || check_archive(*entries) != ArchiveFault::None ||
        p.files->info(archive_file, &info) != FileStatus::Ok) {
        fail_early(4);
        return false;
    }
    std::uint64_t block = 0;
    if (p.files->block_size(p.root, &block) != FileStatus::Ok || block == 0) block = 4096;
    const Room room = check_room(p.files, p.root, room_for_unpacking(info.size, *entries, block));
    if (!room.enough) {
        fail_early(4, "MSG_NEED_ROOM", {{"n", std::to_string(room.needed_mib)}, {"m", std::to_string(room.free_mib)}});
        return false;
    }
    if (stopped()) {
        fail_early(4);
        return false;
    }
    return true;
}

// Step 5, into an empty staging folder.
bool CompleteDownload::Impl::unpack(const std::string& archive_file, const std::vector<ArchiveEntry>& entries) {
    mark(5);
    std::uint64_t file_count = 0;
    for (const ArchiveEntry& entry : entries) file_count += entry.is_folder ? 0 : 1;
    if (remove_tree(p.files, staging()) != FileStatus::Ok) return false;
    const bool unpacked = p.unpacker->unpack(archive_file, staging(), [this, file_count](std::uint64_t written) {
        p.jobs->progress(5, written, file_count);
        return !stopped();
    });
    return unpacked && !stopped();
}

// Step 6. The archive's listing was checked before; this looks at what is really there.
bool CompleteDownload::Impl::unpacked_is_sound() {
    mark(6);
    std::vector<std::string> found;
    int odd = 0;
    if (!files_under(p.files, staging(), &found, &odd) || odd > 0 || stopped()) return false;
    const ListingBuild check = Listing::build(p.files, unpacked() + "/" + kSongLengths, listing_check());
    p.files->remove(listing_check());
    return check.ok && !stopped();
}

// ---- Steps 7 and 8: the collection itself ------------------------------------------------------------------------

// A run that was cut off in here, with what its marker says.
void CompleteDownload::Impl::take_up_again(const Marker& marker) {
    archive = marker.archive;
    release = marker.release;
    move_and_finish(true);
}

// `again`: the steps have been begun before. Nothing is moved until the marker says so: with the marker of step 6, the
// next start would take the collection for untouched and throw away the files still to be moved (FIND-043). So that
// failure still counts as step 6's. A run taken up again has such a marker already, whether or not it can be written.
void CompleteDownload::Impl::move_and_finish(bool again) {
    p.jobs->no_stopping();
    if (!mark(7) && !again) return fail_early(6);
    if (!move_into_place(again)) return fail_late(7);
    mark(8);
    if (!clean_up()) return fail_late(8);
    const int complete = release_now_complete();
    write_marker(p.files, p.cache, Marker());
    unfinished = false;
    end_done(complete);
}

bool CompleteDownload::Impl::move_into_place(bool again) {
    FileInfo info;
    if (!again || p.files->info(listing_old(), &info) != FileStatus::Ok) {
        if (copy_safely(p.files, listing_file(), listing_old(), kListingFileLimit) != FileStatus::Ok) return false;
    }
    if (!move_unpacked(p.files, unpacked(), p.root)) return false;
    if (!Listing::build(p.files, database(), listing_file()).ok) return false;
    Listing old_listing, now;
    if (!old_listing.open(p.files, listing_old(), "") || !now.open(p.files, listing_file(), database())) return false;
    return remove_dropped(p.files, old_listing, now, p.root);
}

// Step 8: what the job leaves behind goes. An archive that cannot be deleted does not fail the job.
bool CompleteDownload::Impl::clean_up() {
    if (!archive.empty()) {
        discard_partial(p.files, p.cache, archive);
    } else {
        discard_archives(p.files, p.cache);   // the marker did not name it
    }
    return remove_tree(p.files, staging()) == FileStatus::Ok && p.files->remove(listing_old()) == FileStatus::Ok;
}

// FIND-031. A marker written before markers named their release leaves it to the root's hv_sids.txt, which the move
// has made the new one.
int CompleteDownload::Impl::release_now_complete() {
    Bytes hv_sids;
    if (release != 0) return release;
    if (p.files->read(p.root + "/" + kHvSids, kHvSidsReadLimit, &hv_sids) != FileStatus::Ok) return 0;
    return read_release(hv_sids);
}

// ---- How the job ends --------------------------------------------------------------------------------------------

void CompleteDownload::Impl::clear_away() {
    remove_tree(p.files, staging());
    p.files->remove(listing_check());
    write_marker(p.files, p.cache, Marker());
}

// In steps 1 to 6. A partial archive stays, for the next attempt (SPEC-147).
void CompleteDownload::Impl::fail_early(int step, const std::string& notice, const About& about) {
    clear_away();
    end_failed(step, notice, about);
}

// In step 7 or 8.
void CompleteDownload::Impl::fail_late(int step) {
    unfinished = true;
    end_failed(step, "", {});
}

// `notice`: what to say in place of MSG_DOWNLOAD_FAILED; "" for that one.
void CompleteDownload::Impl::end_failed(int step, const std::string& notice, const About& about) {
    p.ui->post([this, step, notice, about] {
        if (switched_off.exchange(false) && p.play) p.play->playing_on();
        p.jobs->end();
        if (p.notices) {
            if (!notice.empty()) p.notices->raise(notice, about);
            else p.notices->raise("MSG_DOWNLOAD_FAILED", words("step", static_cast<std::uint64_t>(step)));
        }
        if (p.listener) p.listener->download_failed(step);
    });
}

// `complete`: the release the collection now holds complete; 0 if it is not known.
void CompleteDownload::Impl::end_done(int complete) {
    p.ui->post([this, complete] {
        if (switched_off.exchange(false) && p.play) p.play->playing_on();
        p.jobs->end();
        if (p.state && complete > 0) p.state->set_hvsc_complete_release(complete);
        if (p.notices) p.notices->raise("MSG_DOWNLOAD_DONE", {});
        if (p.listener) p.listener->download_done();
    });
}

// ---- What starts it ----------------------------------------------------------------------------------------------

CompleteDownload::CompleteDownload(const CompleteDownloadParts& parts) : impl_(new Impl) { impl_->p = parts; }
CompleteDownload::~CompleteDownload() = default;

bool CompleteDownload::start(int release) {
    Impl* s = impl_.get();
    if (s->p.jobs->running() || s->unfinished) return false;
    s->p.gate->ask([s, release] {
        if (s->unfinished || !s->p.jobs->begin(JobKind::Download)) return;
        s->archive.clear();
        s->wanted = release > 0 ? release : 0;
        s->release = 0;
        s->p.long_worker->post([s] { s->check_first(); });
    });
    return true;
}

// This runs on the long worker already, and before the UI thread has shown anything, so the steps are run here and now;
// only the player is switched off by a message.
void CompleteDownload::recover() {
    Impl* s = impl_.get();
    const Marker marker = read_marker(s->p.files, s->p.cache);
    if (marker.step == 0) return;
    if (marker.step <= 6) return s->clear_away();
    s->unfinished = true;
    if (!s->p.jobs->begin(JobKind::Download)) return;   // "Finish the download" is offered instead
    s->switched_off = true;
    s->p.ui->post([s] {
        if (s->p.play) s->p.play->playing_off();
    });
    s->take_up_again(marker);
}

bool CompleteDownload::unfinished() const { return impl_->unfinished; }

bool CompleteDownload::finish() {
    Impl* s = impl_.get();
    if (!s->unfinished || !s->p.jobs->begin(JobKind::Download)) return false;
    if (s->p.play) s->p.play->playing_off();
    s->switched_off = true;
    s->p.long_worker->post([s] { s->take_up_again(read_marker(s->p.files, s->p.cache)); });
    return true;
}

}  // namespace spz
