// SPDX-License-Identifier: GPL-3.0-or-later
// The tunes an update found changed (changed_paths.h).
//
// A line that is no HVSC path is passed over: a request is made by what is read here (SPEC-154). A file that cannot be
// read or written is no failure to tell: the tune on the device is then played as it is.
#include "changed_paths.h"

#include <cstddef>
#include <cstdint>
#include <iterator>

#include "spz/paths.h"
#include "spz/safe_file.h"
#include "spz/types.h"

namespace spz::hvsc_detail {

namespace {

const std::size_t kChangedLimit = 16u * 1024 * 1024;

}  // namespace

bool ChangedPaths::has(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    return paths_.count(path) > 0;
}

void ChangedPaths::remove(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    if (paths_.erase(path) > 0) save();
}

void ChangedPaths::update(const std::function<bool(const std::string&)>& still_listed,
                          const std::function<void(std::set<std::string>*)>& add_to) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    for (auto it = paths_.begin(); it != paths_.end();) it = still_listed(*it) ? std::next(it) : paths_.erase(it);
    add_to(&paths_);
    save();
}

void ChangedPaths::load() {
    if (loaded_) return;
    loaded_ = true;
    Bytes bytes;
    if (files_->read(file_, kChangedLimit, &bytes) != FileStatus::Ok) return;
    std::string line;
    for (const std::uint8_t c : bytes) {
        if (c == '\n') {
            if (is_hvsc_path(line)) paths_.insert(line);
            line.clear();
        } else if (c != '\r') {
            line += static_cast<char>(c);
        }
    }
    if (is_hvsc_path(line)) paths_.insert(line);
}

void ChangedPaths::save() {
    if (paths_.empty()) {
        files_->remove(file_);
        return;
    }
    std::string text;
    for (const std::string& path : paths_) text += path + "\n";
    safe_write(files_, file_, Bytes(text.begin(), text.end()), FolderFlush::Ignored);
}

}  // namespace spz::hvsc_detail
