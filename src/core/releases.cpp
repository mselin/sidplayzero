// SPDX-License-Identifier: GPL-3.0-or-later
// Releases (SPEC-148): the check for a newer one, the update to it, and what the update does with the tunes that are
// on the device.
//
// An update brings HVSC's documents, not its tunes. The tunes on the device were fetched under the old release, and the
// new one may have moved, changed or dropped them. What each one is can only be told while both listings are at hand,
// so the old listing is kept open over the update. A file is HVSC's as long as its bytes are the ones the old listing
// gives; any other is the user's, and is left alone.
//
// A collection that is complete is kept complete: its update is the complete download of the newer release (FIND-031).
#include "spz/releases.h"

#include <atomic>
#include <set>
#include <utility>

#include "changed_paths.h"
#include "hvsc_files.h"
#include "setup_steps.h"
#include "spz/listing.h"
#include "spz/md5.h"
#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/tune.h"
#include "spz/types.h"

namespace spz {

using namespace hvsc_detail;

namespace {

const int kListingBatch = 1024;   // the old listing's tunes looked at a time, each batch a copy

}  // namespace

struct Releases::Impl {
    explicit Impl(const ReleasesParts& parts) : p(parts), changed(parts.files, parts.cache) {}

    const ReleasesParts p;
    std::atomic<int> newer{0};   // set on the UI thread by a check, and on the long worker by an update
    ChangedPaths changed;

    // On the long worker.
    void look_for_newer();
    void run_update();
    bool complete_download_wanted(const Listing& listing, int release) const;
    void sort_out_tunes(const Listing& old_listing);
    void move_if_renamed(const Listing& now, const std::string& old_path, const std::string& md5);

    // On the UI thread.
    void tell_check(int offered, int have);
};

Releases::Releases(const ReleasesParts& parts) : impl_(new Impl(parts)) {}
Releases::~Releases() = default;

int Releases::newer() const { return impl_->newer; }

// ---- Checking for a newer release --------------------------------------------------------------------------------

void Releases::check() {
    Impl* s = impl_.get();
    s->p.gate->ask([s] { s->p.long_worker->post([s] { s->look_for_newer(); }); });
}

void Releases::Impl::look_for_newer() {
    const std::string download = p.cache + "/hv_sids.check";
    HttpRequest request;
    request.url = join_url(p.settings.get().url_files, std::string("/") + kHvSids);
    request.to_path = download;
    request.limit_bytes = kDocumentLimitBytes;
    const HttpResult result = p.http->fetch(request, nullptr);
    const auto release_in = [this](const std::string& file) {
        Bytes bytes;
        return p.files->read(file, kHvSidsReadLimit, &bytes) == FileStatus::Ok ? read_release(bytes) : 0;
    };
    const int offered = result.failure == HttpFailure::None ? release_in(download) : 0;
    p.files->remove(download);
    const int have = release_in(p.root + "/" + kHvSids);
    p.ui->post([this, offered, have] { tell_check(offered, have); });
}

// `offered` and `have` are 0 when they are not known. A check that failed leaves what an earlier one found.
void Releases::Impl::tell_check(int offered, int have) {
    if (offered == 0) {
        if (p.notices) p.notices->raise("MSG_CHECK_FAILED", {});
        return;
    }
    newer = offered > have ? offered : 0;
    if (!p.notices) return;
    if (offered > have) p.notices->raise("MSG_HVSC_NEWER", words("m", static_cast<std::uint64_t>(offered)));
    else p.notices->raise("MSG_HVSC_NEWEST", words("n", static_cast<std::uint64_t>(have)));
}

// ---- Updating ----------------------------------------------------------------------------------------------------

bool Releases::update() {
    Impl* s = impl_.get();
    if (s->p.jobs->running()) return false;
    s->p.gate->ask([s] {
        if (!s->p.jobs->begin(JobKind::Update)) return;
        s->p.long_worker->post([s] { s->run_update(); });
    });
    return true;
}

void Releases::Impl::run_update() {
    // The listing in use, kept open: its mapping stays as it is when listing.bin is replaced.
    Listing old_listing;
    old_listing.open(p.files, p.cache + "/listing.bin", p.root + "/" + kSongLengths);
    const int newer_release = newer;
    if (complete_download_wanted(old_listing, newer_release)) {
        p.ui->post([this, newer_release] {
            p.jobs->end();
            p.download->start(newer_release);
        });
        return;
    }
    const SetupOutcome outcome = run_setup_steps(p.files, p.http, p.jobs, p.settings.get().url_files, p.root, p.cache);
    if (outcome.failed_step == 0) {
        if (old_listing.is_open()) sort_out_tunes(old_listing);
        newer = 0;
    }
    p.ui->post([this, outcome] {
        // FIND-031: only the documents came; the collection is no longer complete.
        if (outcome.failed_step == 0 && p.state) p.state->set_hvsc_complete_release(0);
        tell_setup_outcome(outcome, p.jobs, p.notices, p.listener);
    });
}

// Whether the update takes the complete download of `release` in place of the documents: the collection holds the
// release it is set up with complete, and SPEC-145 allows the complete download at this moment.
bool Releases::Impl::complete_download_wanted(const Listing& listing, int release) const {
    if (!p.state || !p.download || !p.unpacker || !p.memory || p.download->unfinished()) return false;
    const int complete = p.state->state().hvsc_complete_release;
    if (complete <= 0 || release <= complete) return false;
    const HvscStatus status = hvsc_status(p.files, listing, p.root);
    if (status.release != complete) return false;
    return download_offer(status, p.files, p.unpacker, p.memory, p.root).offered;
}

// ---- The tunes on the device, after an update --------------------------------------------------------------------

// For each tune the old listing named that is on the device, once the new documents and listing are in place.
void Releases::Impl::sort_out_tunes(const Listing& old_listing) {
    Listing now;
    if (!now.open(p.files, p.cache + "/listing.bin", "")) return;
    const auto still_listed = [&now](const std::string& path) {
        ListedTune listed;
        return now.by_path(path, &listed);
    };
    changed.update(still_listed, [&](std::set<std::string>* fetch_again) {
        const int count = old_listing.tune_count();
        for (int first = 0; first < count; first += kListingBatch) {
            for (const ListedTune& old_tune : old_listing.tunes(first, kListingBatch)) {
                Bytes bytes;
                if (p.files->read(p.root + old_tune.path, kTuneSizeLimit, &bytes) != FileStatus::Ok) continue;   // absent
                const std::string md5 = md5_hex(bytes);
                ListedTune listed;
                if (!now.by_path(old_tune.path, &listed)) {
                    move_if_renamed(now, old_tune.path, md5);
                } else if (listed.md5 != md5 && md5 == old_tune.md5) {
                    fetch_again->insert(old_tune.path);
                }
            }
        }
    });
}

// The new listing has not got the path. If it has these bytes at another one, the file goes there, but never over a
// file that is there already. Otherwise it stays, a tune of the user's own from now on.
void Releases::Impl::move_if_renamed(const Listing& now, const std::string& old_path, const std::string& md5) {
    ListedTune elsewhere;
    if (!now.by_md5(md5, &elsewhere) || elsewhere.path == old_path || !is_hvsc_path(elsewhere.path)) return;
    const std::string to = p.root + elsewhere.path;
    FileInfo info;
    if (p.files->info(to, &info) == FileStatus::Ok) return;
    if (p.files->make_folders(path_text::folder_of(to)) != FileStatus::Ok) return;
    if (p.files->rename(p.root + old_path, to) == FileStatus::Ok) p.files->sync(path_text::folder_of(to));
}

bool Releases::fetch_again(const std::string& path) { return impl_->changed.has(path); }
void Releases::fetched_again(const std::string& path) { impl_->changed.remove(path); }

}  // namespace spz
