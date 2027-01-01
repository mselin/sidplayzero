// SPDX-License-Identifier: GPL-3.0-or-later
// The tunes of a JSidplay2 ".json" playlist (SPEC-176). Private to src/core/{json_names,import_readers}.cpp.
#pragma once

#include <string>
#include <vector>

#include "spz/types.h"

namespace spz {

// The file is an array of objects, and each object's own "filename", if it is a string and not empty, is a tune; an
// object's last one counts. False if the file is anything else, with `names` holding what was read until then. The
// names are bytes as the file has them: not always valid UTF-8. Never fails otherwise, whatever the bytes.
bool read_json_filenames(const Bytes& file, std::vector<std::string>* names);

}  // namespace spz
