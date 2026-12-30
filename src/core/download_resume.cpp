// SPDX-License-Identifier: GPL-3.0-or-later
// A download that can carry on where it was cut (SPEC-147).
//
// The danger in carrying on is to join two halves of different files. So the rest is only asked for when the server
// gave both an ETag and a Last-Modified for what is there, and it is asked for on the condition that they still hold;
// a server that finds they do not sends the whole file, and the HTTP client starts it again from its first byte.
// NAME.part.meta keeps the two values, a line each, and always describes the bytes that are in NAME.part.
#include "spz/download_resume.h"

#include "spz/safe_file.h"
#include "spz/types.h"

namespace spz {

namespace {

const std::size_t kMetaLimit = 64 * 1024;

struct Validators {
    std::string etag;
    std::string last_modified;
};

bool read_meta(Files* files, const std::string& meta, Validators* out) {
    Bytes bytes;
    if (files->read(meta, kMetaLimit, &bytes) != FileStatus::Ok) return false;
    const std::string text(bytes.begin(), bytes.end());
    const std::size_t newline = text.find('\n');
    if (newline == std::string::npos) return false;
    out->etag = text.substr(0, newline);
    std::string rest = text.substr(newline + 1);
    const std::size_t end = rest.find('\n');
    if (end != std::string::npos) rest.resize(end);
    out->last_modified = rest;
    return true;
}

// A value with a line's end in it would be read back as another. It is kept as "", and the file is not carried on.
std::string on_one_line(const std::string& value) {
    return value.find_first_of(std::string("\n\r\0", 3)) == std::string::npos ? value : "";
}

// A file with bytes in it.
bool has_bytes(Files* files, const std::string& path, std::uint64_t* size) {
    FileInfo info;
    if (files->info(path, &info) != FileStatus::Ok || info.is_folder) return false;
    *size = info.size;
    return info.size > 0;
}

}  // namespace

HttpResult download_resumable(Files* files, HttpClient* http, const std::string& url, const std::string& folder,
                              const std::string& name, std::uint64_t limit_bytes,
                              const HttpClient::Progress& progress) {
    const std::string part = folder + "/" + name + kPartEnding;
    const std::string meta = folder + "/" + name + kPartMetaEnding;

    HttpRequest request;
    request.url = url;
    request.to_path = part;
    request.limit_bytes = limit_bytes;
    std::uint64_t size = 0;
    Validators kept;
    if (has_bytes(files, part, &size) && read_meta(files, meta, &kept) && !kept.etag.empty() &&
        !kept.last_modified.empty()) {
        request.resume_from = size;
        request.if_etag = kept.etag;
        request.if_last_modified = kept.last_modified;
    }

    const HttpResult result = http->fetch(request, progress);

    if (!has_bytes(files, part, &size)) {
        discard_partial(files, folder, name);
        return result;
    }
    // The server answered (it gave a status): what it said now describes the file. Without an answer the
    // file is as it was, and so is what its .meta says of it.
    if (result.status != 0) {
        const std::string text = on_one_line(result.etag) + "\n" + on_one_line(result.last_modified) + "\n";
        if (files->write(meta, Bytes(text.begin(), text.end())) != FileStatus::Ok) files->remove(meta);
    }
    return result;
}

void discard_partial(Files* files, const std::string& folder, const std::string& name) {
    files->remove(folder + "/" + name + kPartEnding);
    files->remove(folder + "/" + name + kPartMetaEnding);
}

}  // namespace spz
