// SPDX-License-Identifier: GPL-3.0-or-later
// "Get HVSC" (SPEC-140), and what is known of HVSC on the device: whether it is set up, and which release it is.
//
// The job here is only the frame: the notice gate, the long worker, and the end of it told on the UI thread. Its steps
// are in setup_steps.cpp, because an update of the documents (SPEC-148) runs the same ones.
#include "spz/hvsc_setup.h"

#include <algorithm>
#include <cstddef>

#include "hvsc_files.h"
#include "setup_steps.h"

namespace spz {

using namespace hvsc_detail;

// ---- The job -----------------------------------------------------------------------------------------------------

struct HvscSetup::Impl {
    HvscSetupParts parts;
};

HvscSetup::HvscSetup(const HvscSetupParts& parts) : impl_(new Impl{parts}) {}
HvscSetup::~HvscSetup() = default;

bool HvscSetup::start() {
    const HvscSetupParts p = impl_->parts;
    if (p.jobs->running()) return false;
    p.gate->ask([p] {
        if (!p.jobs->begin(JobKind::Setup)) return;
        if (p.listener) p.listener->hvsc_began();
        p.long_worker->post([p] {
            const SetupOutcome outcome =
                run_setup_steps(p.files, p.http, p.jobs, p.settings.get().url_files, p.root, p.cache);
            p.ui->post([p, outcome] {
                // FIND-031: what was just set up holds the documents only, whatever was marked before.
                if (outcome.failed_step == 0 && p.state) p.state->set_hvsc_complete_release(0);
                tell_setup_outcome(outcome, p.jobs, p.notices, p.listener);
            });
        });
    });
    return true;
}

// ---- The release that hv_sids.txt names --------------------------------------------------------------------------
//
// The file comes from the network, so nothing is taken for granted of it (SPEC-205): the reader looks for one word and
// the number after it, and passes over the rest.

namespace {

bool is_letter(std::uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
bool is_digit(std::uint8_t c) { return c >= '0' && c <= '9'; }

// Whether `word` stands at `at` on its own, and not in a longer one such as "PreRelease" or "Releases".
bool is_word_at(const Bytes& text, std::size_t at, const std::string& word) {
    if (!std::equal(word.begin(), word.end(), text.begin() + static_cast<std::ptrdiff_t>(at))) return false;
    const std::size_t end = at + word.size();
    if (at > 0 && (is_letter(text[at - 1]) || is_digit(text[at - 1]))) return false;
    return end >= text.size() || !is_letter(text[end]);
}

// The first number from `at` on. 0 if there is none, or if it has more than nine digits: no release has such a number,
// and it would not fit.
int first_number(const Bytes& text, std::size_t at) {
    while (at < text.size() && !is_digit(text[at])) ++at;
    int value = 0, digits = 0;
    for (; at < text.size() && is_digit(text[at]); ++at) {
        if (++digits > 9) return 0;
        value = value * 10 + (text[at] - '0');
    }
    return value;
}

}  // namespace

int read_release(const Bytes& hv_sids) {
    const std::string word = "Release";
    for (std::size_t at = 0; at + word.size() <= hv_sids.size(); ++at) {
        if (is_word_at(hv_sids, at, word)) return first_number(hv_sids, at + word.size());
    }
    return 0;
}

// ---- What is on the device, and what fits on it ------------------------------------------------------------------

HvscStatus hvsc_status(Files* files, const Listing& listing, const std::string& root) {
    HvscStatus status;
    FileInfo info;
    status.set_up = listing.is_open() && files->info(root + "/" + kSongLengths, &info) == FileStatus::Ok && !info.is_folder;
    Bytes hv_sids;
    if (files->read(root + "/" + kHvSids, kHvSidsReadLimit, &hv_sids) == FileStatus::Ok) status.release = read_release(hv_sids);
    return status;
}

Room check_room(Files* files, const std::string& destination, std::uint64_t needed_bytes) {
    Room room;
    // Free space that cannot be found out counts as none: the job then stops before it writes.
    std::uint64_t free_bytes = 0;
    if (files->free_bytes(destination, &free_bytes) != FileStatus::Ok) free_bytes = 0;
    room.needed_mib = needed_bytes / kMiB + (needed_bytes % kMiB != 0 ? 1 : 0);
    room.free_mib = free_bytes / kMiB;
    room.enough = free_bytes >= needed_bytes;
    return room;
}

}  // namespace spz
