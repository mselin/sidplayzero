// SPDX-License-Identifier: GPL-3.0-or-later
// Writing a file so that it is never left half-written (SPEC-132), and clearing away what a killed run left behind
// (SPEC-202).
//
// The order is the whole of it. The bytes are flushed before the rename, because a file system may put the new name on
// the card before the contents, and a loss of power then leaves an empty file under a good name. The folder is flushed
// after it, because until then the rename itself may be lost. The temporary file is in the target's own folder: a
// rename is one step only within a file system.
//
// So a temporary file is never worth keeping. One that a killed run left is removed by its name alone, at the next
// start; a partial download is not one of them, and goes by its age.
#include "spz/safe_file.h"

#include <cstring>
#include <vector>

#include "spz/path_text.h"
#include "spz/text.h"

namespace spz {

using path_text::folder_of;
using text::ends_with;

// ---- Writing -----------------------------------------------------------------------------------------------------

FileStatus safe_write(Files* files, const std::string& target, const Bytes& bytes, FolderFlush flush) {
    const FileStatus made = files->make_folders(folder_of(target));
    if (made != FileStatus::Ok) return made;
    const std::string temp = temp_path_for(target);
    const FileStatus written = files->write(temp, bytes);
    if (written != FileStatus::Ok) {
        files->remove(temp);
        return written;
    }
    return safe_commit(files, target, flush);
}

FileStatus safe_commit(Files* files, const std::string& target, FolderFlush flush) {
    const std::string temp = temp_path_for(target);
    FileStatus status = files->sync(temp);
    if (status == FileStatus::Ok) status = files->rename(temp, target);
    if (status != FileStatus::Ok) {
        // The target is as it was. What is left at the temporary name goes now, or at the next start.
        files->remove(temp);
        return status;
    }
    // The target holds the new bytes from here on. A failure to flush the folder is still reported, since
    // the rename may not have reached the card, unless the caller keeps the file all the same.
    const FileStatus flushed = files->sync(folder_of(target));
    return flush == FolderFlush::Ignored ? FileStatus::Ok : flushed;
}

// ---- What a killed run left behind -------------------------------------------------------------------------------

std::string temp_path_for(const std::string& target) {
    const std::size_t slash = target.rfind('/');
    const std::string folder = slash == std::string::npos ? "" : target.substr(0, slash + 1);
    return folder + "." + path_text::last_part(target) + kTempEnding;
}

bool is_temp_name(const std::string& name) {
    // A dot, at least one byte of the target's name, and the ending.
    return name.size() > 1 + std::strlen(kTempEnding) && name[0] == '.' && ends_with(name, kTempEnding);
}

int remove_temp_files(Files* files, const std::string& folder) {
    std::vector<FileInfo> entries;
    if (files->list(folder, &entries) != FileStatus::Ok) return 0;
    int removed = 0;
    for (const FileInfo& entry : entries) {
        if (entry.is_folder || !is_temp_name(entry.name)) continue;
        if (files->remove(folder + "/" + entry.name) == FileStatus::Ok) ++removed;
    }
    return removed;
}

int remove_old_partials(Files* files, const Clock* clock, const std::string& cache_folder) {
    std::vector<FileInfo> entries;
    if (files->list(cache_folder, &entries) != FileStatus::Ok) return 0;
    const std::int64_t now = clock->wall_time_s();
    int removed = 0;
    for (const FileInfo& entry : entries) {
        const bool is_partial = entry.name.size() > std::strlen(kPartEnding) && ends_with(entry.name, kPartEnding);
        if (entry.is_folder || !is_partial) continue;
        if (now - entry.modified_s < kPartMaxAgeS) continue;
        const std::string part = cache_folder + "/" + entry.name;
        if (files->remove(part) != FileStatus::Ok) continue;
        files->remove(part + ".meta");
        ++removed;
    }
    return removed;
}

}  // namespace spz
