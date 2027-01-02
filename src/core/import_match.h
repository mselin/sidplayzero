// SPDX-License-Identifier: GPL-3.0-or-later
// Matching the paths of an imported file to tunes (SPEC-178). Private to src/core/{import_match,importers}.cpp.
#pragma once

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "spz/files.h"
#include "spz/listing.h"

namespace spz {

// For one file being imported: what it looks up in the whole listing it keeps for the next path, so one of these is
// made for a file and thrown away after it.
class TuneMatcher {
public:
    // `listing` may be null, or not open, when the collection is not HVSC's.
    TuneMatcher(Files* files, const std::string& root, const Listing* listing);

    // Importer::match().
    bool match(const std::string& text, const std::string& folder_of_file, std::string* path);

private:
    std::vector<std::string> forms_of(const std::string& text, const std::string& folder_of_file, bool any_case) const;
    bool find_as_it_is(const std::string& form, std::string* path) const;
    bool find_in_any_case(const std::string& form, std::string* path);
    bool find_under_root(const std::string& form, std::string* path) const;
    bool find_by_name(const std::string& name, std::string* path);
    void read_listing();

    Files* files_;
    std::string root_;
    const Listing* listing_;   // null when it is not open
    bool listing_read_ = false;
    std::unordered_map<std::string, std::string> by_lower_path_;
    std::unordered_map<std::string, std::pair<int, std::string>> by_name_;   // how many have it, and the first
};

}  // namespace spz
