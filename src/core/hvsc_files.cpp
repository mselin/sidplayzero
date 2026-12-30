// SPDX-License-Identifier: GPL-3.0-or-later
// What the files that get HVSC share (hvsc_files.h).
#include "hvsc_files.h"

#include <vector>

#include "spz/safe_file.h"
#include "spz/types.h"

namespace spz::hvsc_detail {

const char* const kDocumentNames[5] = {"DOCUMENTS/Songlengths.md5", "DOCUMENTS/STIL.txt", "DOCUMENTS/HVSC.txt",
                                       "DOCUMENTS/BUGlist.txt", "DOCUMENTS/hv_sids.txt"};

FileStatus copy_safely(Files* files, const std::string& from, const std::string& to, std::size_t limit) {
    Bytes bytes;
    const FileStatus status = files->read(from, limit, &bytes);
    if (status != FileStatus::Ok) return status;
    return safe_write(files, to, bytes, FolderFlush::Ignored);
}

// What cannot be listed or removed on the way does not end the walk: the folder itself then cannot be removed, and
// that is the answer.
FileStatus remove_tree(Files* files, const std::string& folder) {
    FileInfo info;
    const FileStatus there = files->info(folder, &info);
    if (there == FileStatus::NotFound) return FileStatus::Ok;
    if (there != FileStatus::Ok) return there;
    if (!info.is_folder || info.is_link) return files->remove(folder);
    std::vector<FileInfo> entries;
    if (files->list(folder, &entries) == FileStatus::Ok) {
        for (const FileInfo& entry : entries) {
            const std::string path = folder + "/" + entry.name;
            if (entry.is_folder && !entry.is_link) remove_tree(files, path);
            else files->remove(path);
        }
    }
    return files->remove(folder);
}

std::uint64_t add_saturating(std::uint64_t a, std::uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

bool parse_size(const std::string& text, std::uint64_t* out) {
    if (text.empty() || text.size() > 20) return false;
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    *out = value;
    return true;
}

std::map<std::string, std::string> words(const std::string& name, std::uint64_t value) {
    return {{name, std::to_string(value)}};
}

}  // namespace spz::hvsc_detail
