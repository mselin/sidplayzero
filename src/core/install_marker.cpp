// SPDX-License-Identifier: GPL-3.0-or-later
// The marker of the complete download (install_marker.h).
//
// It is a few lines of text: "step = N"; "archive = NAME", so that a run taken up again at the next start can delete
// the archive; and "release = N", which that run records as the one the collection holds complete (FIND-031). A marker
// from before a line existed is read without it. The file is read as if anybody could have written it: the archive's
// name goes through archive_name() again, since a file is deleted by it.
#include "install_marker.h"

#include <cstddef>
#include <cstdint>
#include <vector>

#include "hvsc_files.h"
#include "spz/complete_download.h"
#include "spz/safe_file.h"
#include "spz/types.h"

namespace spz {

namespace hvsc_detail {

namespace {

const std::size_t kMarkerLimit = 4096;

std::string marker_path(const std::string& cache) { return cache + "/install.state"; }

std::vector<std::string> lines_of(const Bytes& bytes) {
    std::vector<std::string> lines(1);
    for (const std::uint8_t c : bytes) {
        if (c == '\n') lines.emplace_back();
        else if (c != '\r') lines.back() += static_cast<char>(c);
    }
    return lines;
}

}  // namespace

Marker read_marker(Files* files, const std::string& cache) {
    Marker marker;
    Bytes bytes;
    if (files->read(marker_path(cache), kMarkerLimit, &bytes) != FileStatus::Ok) return marker;
    for (const std::string& line : lines_of(bytes)) {
        if (line.size() == 8 && line.compare(0, 7, "step = ") == 0 && line[7] >= '1' && line[7] <= '8') {
            marker.step = line[7] - '0';
        } else if (line.compare(0, 10, "archive = ") == 0) {
            marker.archive = archive_name(line.substr(10));
        } else if (line.compare(0, 10, "release = ") == 0) {
            const std::string number = line.substr(10);
            std::uint64_t value = 0;
            if (number.size() <= 6 && parse_size(number, &value)) marker.release = static_cast<int>(value);
        }
    }
    return marker.step == 0 ? Marker() : marker;
}

bool write_marker(Files* files, const std::string& cache, const Marker& marker) {
    if (marker.step <= 0) return files->remove(marker_path(cache)) == FileStatus::Ok;
    std::string text = "step = " + std::to_string(marker.step) + "\n";
    if (!marker.archive.empty()) text += "archive = " + marker.archive + "\n";
    if (marker.release > 0) text += "release = " + std::to_string(marker.release) + "\n";
    return safe_write(files, marker_path(cache), Bytes(text.begin(), text.end()), FolderFlush::Ignored) == FileStatus::Ok;
}

std::string archive_name(const std::string& url) {
    std::string name = url.substr(url.rfind('/') + 1);
    const std::size_t query = name.find_first_of("?#");
    if (query != std::string::npos) name.resize(query);
    const char allowed[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.";
    const bool plain = !name.empty() && name.size() <= 200 && name[0] != '.' &&
                       name.find_first_not_of(allowed) == std::string::npos;
    return plain ? name : "HVSC-archive.7z";
}

}  // namespace hvsc_detail

int read_install_marker(Files* files, const std::string& cache) { return hvsc_detail::read_marker(files, cache).step; }

bool write_install_marker(Files* files, const std::string& cache, int step) {
    hvsc_detail::Marker marker;
    marker.step = step;
    return hvsc_detail::write_marker(files, cache, marker);
}

}  // namespace spz
