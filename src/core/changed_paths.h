// SPDX-License-Identifier: GPL-3.0-or-later
// The tunes an update found changed, which are fetched again when next played (SPEC-148). They are kept in the cache as
// changed.txt, an HVSC path to a line, so that they outlast the app. Private to src/core/{changed_paths,releases}.cpp.
#pragma once

#include <functional>
#include <mutex>
#include <set>
#include <string>

#include "spz/files.h"

namespace spz::hvsc_detail {

// Any thread may call these; the file is read when the first of them needs it.
class ChangedPaths {
public:
    ChangedPaths(Files* files, const std::string& cache) : files_(files), file_(cache + "/changed.txt") {}

    bool has(const std::string& path);
    void remove(const std::string& path);   // written at once

    // After an update: forgets the paths that `still_listed` says no to, then lets `add_to` add those found now, and
    // writes the file. Both are called with the lock held, so a question from the fetcher waits for the end of it.
    void update(const std::function<bool(const std::string&)>& still_listed,
                const std::function<void(std::set<std::string>*)>& add_to);

private:
    void load();   // both: with the lock held
    void save();

    Files* files_;
    const std::string file_;
    std::mutex mutex_;   // over what follows
    bool loaded_ = false;
    std::set<std::string> paths_;
};

}  // namespace spz::hvsc_detail
