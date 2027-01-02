// SPDX-License-Identifier: GPL-3.0-or-later
// The lines of a playlist's file, as the files of the lists read and write them (SPEC-170, SPEC-175, SPEC-179).
// Private to src/core/{playlist,playlist_export,import_readers,importers}.cpp; lists_text::split_lines() and
// as_utf8(), which the callers outside use too, are declared in spz/playlist.h.
#pragma once

#include <cstddef>
#include <string>

#include "spz/playlist.h"
#include "spz/types.h"

namespace spz::lists_text {

// A subtune number, 1 to 256, of at most `digits` digits; 0 for anything else.
int subtune_number(const std::string& text, std::size_t digits);

// A text that is to stand on one line, with a space for each byte that would end the line (LF, CR, the zero byte).
// Other control characters stay: a missing entry holds its text as it was found (SPEC-154).
std::string one_line(std::string text);

// Adds a line, and the line feed that ends it.
void put_line(const std::string& line, Bytes* out);
// Adds the two lines every list begins with.
void put_head(const std::string& name, Bytes* out);
// Adds the "#EXTINF:" line: the length, -1 when it is not known, and "author - title".
void put_extinf(const PlaylistEntry& entry, Bytes* out);

}  // namespace spz::lists_text
