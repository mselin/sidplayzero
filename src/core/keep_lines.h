// SPDX-License-Identifier: GPL-3.0-or-later
// The form settings.ini and state.ini share (SPEC-130, SPEC-131, SPEC-133): `key = value` lines, read so that the file
// can be written back with what the app does not understand kept as it was. Private to
// src/core/{keep_lines,settings_values,settings_file,state_file}.cpp.
#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "spz/limits.h"
#include "spz/types.h"

namespace spz::keep {

// One line of the file as it is kept for writing again.
struct KeptLine {
    std::string key;   // a known key, written with the value in force; "" for a line kept as it was
    std::string raw;   // the line as it was found
};

// What reading a file gives, before its values are looked at.
struct Lines {
    bool used = true;     // false: larger than the limit, or not valid UTF-8; nothing of it is used
    bool fault = false;   // a line that is not empty, a comment or key = value; a known key given twice
    std::vector<std::pair<std::string, std::string>> values;   // each known key once, with its last value,
                                                               // in the order of its first line
    std::vector<KeptLine> kept;   // what the file is written back from: the comments, the empty lines and
                                  // the lines of unknown keys as they were, each known key at its first line
};

// Reads a file of this form. `known` says which keys are the app's. Never fails, whatever the bytes; takes time in
// proportion to them.
Lines read_lines(const Bytes& file, FileKind kind, const std::set<std::string>& known);

// Whether a value can be written on a line of the file and read back as it is: valid UTF-8, no control
// character, and no space at either end (those are not part of a value).
bool fits_a_line(const std::string& value);

// A number of at most `digits` decimal digits, nine at most, and nothing else; -1 if it is not one.
int small_number(const std::string& text, std::size_t digits);

// `on` or `off`. False, with `out` as it was, for any other word.
bool on_off(const std::string& text, bool* out);

}  // namespace spz::keep
