// SPDX-License-Identifier: GPL-3.0-or-later
// The marker of the complete download (SPEC-144): install.state in the cache, which says at the next start how far a
// run that was cut off had come. Private to src/core/{install_marker,complete_download}.cpp.
#pragma once

#include <string>

#include "spz/files.h"

namespace spz::hvsc_detail {

struct Marker {
    int step = 0;          // 1 to 8; 0: there is no marker, and the rest is empty
    std::string archive;   // the archive's name in the cache, without the ending of a partial file
    int release = 0;       // the release the job takes; 0: not named
};

Marker read_marker(Files* files, const std::string& cache);

// Writes the marker, or removes it when its step is 0. False if that could not be done: the marker is then as it was.
bool write_marker(Files* files, const std::string& cache, const Marker& marker);

// The name of the archive's file in the cache: the last part of its address if that is a plain name, else a name of
// the app's own. The result has no slash and does not begin with a dot, so it names a file in the cache and no other.
std::string archive_name(const std::string& url);

}  // namespace spz::hvsc_detail
