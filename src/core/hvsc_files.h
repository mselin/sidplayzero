// SPDX-License-Identifier: GPL-3.0-or-later
// What the files that get HVSC share, and nothing outside them uses: the names of HVSC's documents, a copy through
// SPEC-132's safe write, the clearing of a folder, and a few small sums. Private to src/core.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "spz/files.h"

namespace spz {
namespace hvsc_detail {

// The documents, under the root and under `url_files`, and the song length file among them.
extern const char* const kDocumentNames[5];   // in the order SPEC-140 names them
const char kSongLengths[] = "DOCUMENTS/Songlengths.md5";
const char kHvSids[] = "DOCUMENTS/hv_sids.txt";
// hv_sids.txt is two lines; what is read of it at most (SPEC-204).
const std::size_t kHvSidsReadLimit = 64 * 1024;

// Reads a file of at most `limit` bytes and writes it at `to` through SPEC-132's safe write. The area's
// files are kept once renamed into place: a folder that cannot be flushed after it is no failure
// (FolderFlush::Ignored), and neither is it for the area's other safe writes.
FileStatus copy_safely(Files* files, const std::string& from, const std::string& to, std::size_t limit);

// Removes a folder and everything in it, without following links. Ok if it was not there.
FileStatus remove_tree(Files* files, const std::string& folder);

const std::uint64_t kMiB = 1024ull * 1024ull;

// The sum, or the highest number there is when it does not fit: a size that somebody else gave is never made small
// by adding to it.
std::uint64_t add_saturating(std::uint64_t a, std::uint64_t b);

// A decimal number of at most 20 digits that fits in 64 bits, and nothing beside it. False for any other text.
bool parse_size(const std::string& text, std::uint64_t* out);

// The words of a notice, for NoticeSink::raise.
std::map<std::string, std::string> words(const std::string& name, std::uint64_t value);

}  // namespace hvsc_detail
}  // namespace spz
