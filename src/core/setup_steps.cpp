// SPDX-License-Identifier: GPL-3.0-or-later
// Setting HVSC up, steps 2 to 6 of SPEC-140.
//
// The rule that shapes this file is that a failure leaves what was there before untouched. So the documents come into
// a folder of their own in the cache, and are checked there; nothing under the root changes before step 5. From then
// on every change can be taken back (Placing), until the listing has been built from the new song length file.
//
// The root counts as set up once it has a song length file that gives a listing. That file is therefore moved last:
// a run cut off half-way does not look like one that ended.
#include "setup_steps.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "hvsc_files.h"
#include "spz/listing.h"
#include "spz/path_text.h"
#include "spz/paths.h"

namespace spz::hvsc_detail {

using path_text::last_part;

namespace {

// ---- Putting the documents in place, and taking them out again ---------------------------------------------------

bool exists(Files* files, const std::string& path) {
    FileInfo info;
    return files->info(path, &info) == FileStatus::Ok;
}

// The song length file last, for the reason at the top.
std::vector<std::string> move_order() {
    std::vector<std::string> order;
    for (const char* name : kDocumentNames) {
        if (std::string(name) != kSongLengths) order.push_back(name);
    }
    order.push_back(kSongLengths);
    return order;
}

// Steps 5 and 6 as something that can be undone. What is about to be replaced is first copied aside, all of it, and
// only then is anything put in place.
class Placing {
public:
    Placing(Files* files, const std::string& root, const std::string& work) : files_(files), root_(root), work_(work) {}

    // Step 5. False if a document could not be put in place; everything is undone then.
    bool place_documents() {
        if (make_folders() && copy_old_aside() && put_new_in_place()) return true;
        undo();
        return false;
    }

    // Puts back what was there before, as well as it can.
    void undo() {
        for (auto it = placed_.rbegin(); it != placed_.rend(); ++it) {
            const bool was_there = std::find(kept_aside_.begin(), kept_aside_.end(), *it) != kept_aside_.end();
            if (was_there) copy_safely(files_, aside(*it), target(*it), kDocumentLimitBytes);
            else files_->remove(target(*it));
        }
        placed_.clear();
        if (!documents_were_there_) files_->remove(root_ + "/DOCUMENTS");   // only if it is empty
        if (!root_was_there_) files_->remove(root_);
    }

private:
    std::string target(const std::string& name) const { return root_ + "/" + name; }
    std::string aside(const std::string& name) const { return work_ + "/aside/" + last_part(name); }

    bool make_folders() {
        const std::string documents = root_ + "/DOCUMENTS";
        root_was_there_ = exists(files_, root_);
        documents_were_there_ = exists(files_, documents);
        return files_->make_folders(documents) == FileStatus::Ok && files_->make_folders(work_ + "/aside") == FileStatus::Ok;
    }

    // A folder or a link where a document belongs is not HVSC's, and is not replaced: the step fails.
    bool copy_old_aside() {
        for (const std::string& name : move_order()) {
            FileInfo info;
            if (files_->info(target(name), &info) != FileStatus::Ok) continue;
            if (info.is_folder || info.is_link) return false;
            if (copy_safely(files_, target(name), aside(name), kDocumentLimitBytes) != FileStatus::Ok) return false;
            kept_aside_.push_back(name);
        }
        return true;
    }

    bool put_new_in_place() {
        for (const std::string& name : move_order()) {
            const std::string fetched = work_ + "/" + last_part(name);
            if (copy_safely(files_, fetched, target(name), kDocumentLimitBytes) != FileStatus::Ok) return false;
            placed_.push_back(name);
        }
        return true;
    }

    Files* files_;
    std::string root_, work_;
    bool root_was_there_ = true, documents_were_there_ = true;
    std::vector<std::string> kept_aside_, placed_;
};

// ---- Fetching and checking ---------------------------------------------------------------------------------------

// Step 3: each document whole, into `work`. A document's size is not known before its answer comes, so the total that
// is shown grows as they come.
bool fetch_documents(Files* files, HttpClient* http, Jobs* jobs, const std::string& url_files, const std::string& work) {
    std::uint64_t before = 0;
    for (const char* name : kDocumentNames) {
        HttpRequest request;
        request.url = join_url(url_files, std::string("/") + name);
        request.to_path = work + "/" + last_part(name);
        request.limit_bytes = kDocumentLimitBytes;
        const HttpResult result = http->fetch(request, [jobs, before](std::uint64_t done, std::uint64_t total) {
            jobs->progress(3, before + done, total == 0 ? 0 : before + total);
            return !jobs->stop_asked();
        });
        if (result.failure != HttpFailure::None || jobs->stop_asked()) return false;
        FileInfo info;
        if (files->info(request.to_path, &info) == FileStatus::Ok) before += info.size;
    }
    return true;
}

// Step 4: whether the song length file gives a listing with a tune in it, and hv_sids.txt names a release. The listing
// is built only to see that it can be; step 6 builds the one that is used.
bool check_documents(Files* files, const std::string& work, int* release) {
    const std::string trial = work + "/listing.check";
    const ListingBuild check = Listing::build(files, work + "/" + last_part(kSongLengths), trial);
    Bytes hv_sids;
    if (files->read(work + "/" + last_part(kHvSids), kHvSidsReadLimit, &hv_sids) == FileStatus::Ok) {
        *release = read_release(hv_sids);
    }
    return check.ok && check.tunes >= 1 && *release != 0;
}

}  // namespace

// ---- The steps in their order ------------------------------------------------------------------------------------

SetupOutcome run_setup_steps(Files* files, HttpClient* http, Jobs* jobs, const std::string& url_files,
                             const std::string& root, const std::string& cache) {
    const std::string work = cache + "/hvsc-download";
    SetupOutcome outcome;
    const auto fail = [&](int step) {
        outcome.failed_step = step;
        outcome.stopped = jobs->stop_asked();
        return outcome;
    };
    const auto clear_and_fail = [&](int step) {
        remove_tree(files, work);
        return fail(step);
    };

    jobs->progress(2, 0, 0);
    outcome.room = check_room(files, root, kSetupRoomBytes);
    if (!outcome.room.enough || jobs->stop_asked()) return fail(2);

    jobs->progress(3, 0, 0);
    remove_tree(files, work);   // what a run that was cut off may have left
    if (files->make_folders(work) != FileStatus::Ok) return fail(3);
    if (!fetch_documents(files, http, jobs, url_files, work)) return clear_and_fail(3);

    jobs->progress(4, 0, 0);
    if (!check_documents(files, work, &outcome.release) || jobs->stop_asked()) return clear_and_fail(4);
    files->remove(work + "/listing.check");

    jobs->progress(5, 0, 0);
    Placing placing(files, root, work);
    if (!placing.place_documents()) return clear_and_fail(5);

    // From here on there is nothing to stop, so a failure is never told as a stop.
    jobs->progress(6, 0, 0);
    if (!Listing::build(files, root + "/" + kSongLengths, cache + "/listing.bin").ok) {
        placing.undo();
        outcome.failed_step = 6;
    }
    remove_tree(files, work);
    return outcome;
}

void tell_setup_outcome(const SetupOutcome& outcome, Jobs* jobs, NoticeSink* notices, HvscListener* listener) {
    jobs->end();
    if (outcome.failed_step == 0) {
        if (notices) notices->raise("MSG_HVSC_READY", words("n", static_cast<std::uint64_t>(outcome.release)));
        if (listener) listener->hvsc_ready(outcome.release);
        return;
    }
    if (notices) {
        if (outcome.failed_step == 2 && !outcome.room.enough) {
            notices->raise("MSG_NEED_ROOM", {{"n", std::to_string(outcome.room.needed_mib)},
                                             {"m", std::to_string(outcome.room.free_mib)}});
        } else {
            notices->raise("MSG_HVSC_FAILED", words("step", static_cast<std::uint64_t>(outcome.failed_step)));
        }
    }
    if (listener) listener->hvsc_failed(outcome.stopped ? 0 : outcome.failed_step);
}

}  // namespace spz::hvsc_detail
