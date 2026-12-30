// SPDX-License-Identifier: GPL-3.0-or-later
// Fetching one tune (SPEC-141, SPEC-154).
//
// What comes from the network is not trusted, and neither is the path it was asked for. The path must be an HVSC path
// that the listing names, before anything is asked or written. The answer goes to a temporary file, and gets the
// tune's name only once its MD5 is the one the listing gives and it has passed the check of SPEC-203. So a file with
// a tune's name is that tune, whole, and any failure leaves the folder as it was.
//
// A tune that an update found changed (SPEC-148) is fetched over the one on the device. That one can still be played,
// so for it no failure is told: the old file stays, and is played.
#include "fetch_tune.h"

#include "hvsc_files.h"
#include "spz/md5.h"
#include "spz/path_text.h"
#include "spz/paths.h"
#include "spz/safe_file.h"
#include "spz/tune.h"

namespace spz::hvsc_detail {

namespace {

std::string message_of(HttpFailure failure) {
    switch (failure) {
        case HttpFailure::None: return "";
        case HttpFailure::NotFound: return "MSG_FETCH_NOT_FOUND";
        case HttpFailure::Network:
        case HttpFailure::Tls: return "MSG_FETCH_NETWORK";
        case HttpFailure::TooLarge: return "MSG_FETCH_TOO_LARGE";
        case HttpFailure::CannotWrite: return "MSG_CANNOT_WRITE";
        case HttpFailure::CardFull: return "MSG_CARD_FULL";
        case HttpFailure::Cancelled: break;
    }
    return "";
}

// What is wrong with a file that was fetched; "" for the tune that was asked for. The MD5 comes first, so that an
// answer that is no tune at all is a mismatch (FIND-021).
std::string wrong_with(Files* files, const std::string& file, const std::string& md5) {
    Bytes bytes;
    const FileStatus read = files->read(file, kTuneSizeLimit, &bytes);
    if (read == FileStatus::TooLarge) return "MSG_FETCH_TOO_LARGE";
    if (read != FileStatus::Ok) return "MSG_CANNOT_WRITE";
    if (md5_hex(bytes) != md5) return "MSG_FETCH_MISMATCH";
    return check_tune(bytes);
}

// The request, the checks and the rename, with everything ready for them.
FetchOutcome request_tune(const FetcherParts& parts, const std::string& path, const std::string& target,
                          const std::string& md5, const std::atomic<bool>& cancel) {
    FetchOutcome outcome;
    const std::string temporary = temp_path_for(target);
    HttpRequest request;
    request.url = join_url(parts.settings.get().url_files, path);
    request.to_path = temporary;
    request.limit_bytes = kTuneSizeLimit;
    outcome.requested = true;
    const HttpResult result =
        parts.http->fetch(request, [&cancel](std::uint64_t, std::uint64_t) { return !cancel.load(); });
    outcome.cancelled = result.failure == HttpFailure::Cancelled || cancel;
    if (result.failure != HttpFailure::None) outcome.message = message_of(result.failure);
    else if (!outcome.cancelled) outcome.message = wrong_with(parts.files, temporary, md5);

    if (outcome.cancelled || !outcome.message.empty()) {
        FileInfo left;
        if (parts.files->info(temporary, &left) == FileStatus::Ok) parts.files->remove(temporary);
        return outcome;
    }
    outcome.arrived = safe_commit(parts.files, target, FolderFlush::Ignored) == FileStatus::Ok;
    if (!outcome.arrived) outcome.message = "MSG_CANNOT_WRITE";
    return outcome;
}

// The room and the folder, then the request.
FetchOutcome fetch_to(const FetcherParts& parts, const std::string& path, const std::string& target,
                      const std::string& md5, const std::atomic<bool>& cancel) {
    FetchOutcome outcome;
    std::uint64_t free_bytes = 0;
    if (parts.files->free_bytes(target, &free_bytes) != FileStatus::Ok || free_bytes < kFetchRoomBytes) {
        outcome.message = "MSG_CARD_FULL";
    } else if (parts.files->make_folders(path_text::folder_of(target)) != FileStatus::Ok) {
        outcome.message = "MSG_CANNOT_WRITE";
    } else if (cancel) {
        outcome.cancelled = true;
    } else {
        outcome = request_tune(parts, path, target, md5, cancel);
    }
    return outcome;
}

}  // namespace

FetchOutcome fetch_tune(const FetcherParts& parts, const std::string& path, const std::atomic<bool>& cancel) {
    ListedTune listed;
    if (!is_hvsc_path(path) || parts.listing == nullptr || !parts.listing->by_path(path, &listed)) {
        FetchOutcome refused;
        refused.message = "MSG_ENTRY_MISSING";
        return refused;
    }
    const std::string target = parts.root + path;
    FileInfo info;
    const bool present = parts.files->info(target, &info) == FileStatus::Ok;
    if (present && (parts.changed == nullptr || !parts.changed->fetch_again(path))) return FetchOutcome();

    FetchOutcome outcome = fetch_to(parts, path, target, listed.md5, cancel);
    if (present) {
        outcome.message.clear();
        if (outcome.arrived) parts.changed->fetched_again(path);
    }
    return outcome;
}

}  // namespace spz::hvsc_detail
