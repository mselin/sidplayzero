// SPDX-License-Identifier: GPL-3.0-or-later
// What step 7 of the complete download does to the collection (SPEC-144): the unpacked files moved over their places,
// and the files that only the old release had taken away. Private to src/core/{collection_move,complete_download}.cpp.
#pragma once

#include <string>
#include <vector>

#include "spz/files.h"
#include "spz/listing.h"

namespace spz::hvsc_detail {

// The files under a folder, by their paths inside it, sorted within each folder. Links and special files are not
// followed; they are counted in `odd`. False if a folder could not be listed.
bool files_under(Files* files, const std::string& folder, std::vector<std::string>* out, int* odd);

// Renames each unpacked file that belongs in the collection over its place under `root`. False at the first that
// fails: what has been moved stays moved, and calling again moves the rest. Nothing to move is no failure.
bool move_unpacked(Files* files, const std::string& unpacked, const std::string& root);

// Removes each tune that the old listing names and the new one does not, if the file still has the MD5 the old
// listing gives. False if one could not be removed.
bool remove_dropped(Files* files, const Listing& old_listing, const Listing& now, const std::string& root);

}  // namespace spz::hvsc_detail
