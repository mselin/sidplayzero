// SPDX-License-Identifier: GPL-3.0-or-later
// The table of SPEC-130 as the settings file needs it. Private to src/core/{settings_values,settings_file}.cpp.
#pragma once

#include <string>

#include "spz/settings.h"

namespace spz::keep {

// Sets a setting from the file's form if the table allows the value, whatever the parts built. False, changing
// nothing, if it does not.
bool set_by_table(Settings* settings, const std::string& key, const std::string& text);

// Whether the part a setting's value belongs to is built (SPEC-115). A setting's default belongs to no part.
bool part_built(const std::string& key, const std::string& text);

}  // namespace spz::keep
