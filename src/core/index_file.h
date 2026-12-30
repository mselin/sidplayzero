// SPDX-License-Identifier: GPL-3.0-or-later
// The bytes of index.bin (SPEC-160), written and read. For index.cpp; what others may ask of the file is
// read_index(), in spz/index.h.
#pragma once

#include <vector>

#include "spz/index.h"

namespace spz {

// `complete` is whether the build that made the records ran to its end.
Bytes write_index(const IndexHeader& header, bool complete, const std::vector<IndexEntry>& records);

// False, with nothing changed, if the file is not one that this build writes, whole and in order. `complete` may be
// nullptr.
bool read_index_file(const Bytes& file, IndexHeader* header, std::vector<IndexEntry>* records, bool* complete);

}  // namespace spz
