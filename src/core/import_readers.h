// SPDX-License-Identifier: GPL-3.0-or-later
// Which files the importer takes (SPEC-175). Private to src/core/{import_readers,importers}.cpp; the readers themselves
// are declared in spz/importers.h.
#pragma once

#include <string>

namespace spz {

// Whether a file's name has an ending an importer goes with, and something before it. Also in a build that leaves that
// importer out (part `import-more`): read_import() then finds nothing in the file.
bool is_import_name(const std::string& name);

}  // namespace spz
