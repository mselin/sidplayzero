// SPDX-License-Identifier: GPL-3.0-or-later
// The settings in force and their file (SPEC-130, SPEC-133). What each setting may be is in settings_values.cpp.
//
// The settings are changed on the UI thread, and read on it without a lock; a worker takes a copy under the lock. The
// file is written by the save worker, from a text made here at the moment of the change, so that a save never looks at
// settings that have moved on.
//
// The file belongs to the user. A fault in it costs the setting it is in and no other, and the file as it was found is
// put aside before the app writes its own (SPEC-133). If it cannot be put aside, as on a full card, the app does not
// write its own either: what the user wrote is worth more than what the app would save. Each save tries again first.
#include "spz/settings_file.h"

#include <atomic>
#include <utility>

#include "keep_lines.h"
#include "settings_values.h"
#include "spz/limits.h"
#include "spz/safe_file.h"

namespace spz {

// ---- Reading the file --------------------------------------------------------------------------------------------

namespace {

// read_settings(), and what SettingsFile keeps to write the file again.
SettingsRead read_full(const Bytes& file, keep::Lines* lines, std::set<std::string>* as_found) {
    SettingsRead read;
    *lines = keep::read_lines(file, FileKind::Settings, {setting_keys().begin(), setting_keys().end()});
    read.used = lines->used;
    read.fault = lines->fault;
    for (const auto& pair : lines->values) {
        Settings tried = read.settings;
        if (!keep::set_by_table(&tried, pair.first, pair.second)) {
            read.fault = true;             // the setting keeps its default
        } else if (!keep::part_built(pair.first, pair.second)) {
            as_found->insert(pair.first);  // kept for a build with the part; here, the default
        } else {
            read.settings = tried;
        }
    }
    return read;
}

// Where a faulty file is put: PATH.bad, else the first of PATH.bad.2, PATH.bad.3 ... that no file has.
std::string free_bad_name(Files* files, const std::string& path) {
    std::string name = path + ".bad";
    for (int n = 2; n < 10000; ++n) {
        FileInfo info;
        if (files->info(name, &info) == FileStatus::NotFound) break;
        name = path + ".bad." + std::to_string(n);
    }
    return name;
}

}  // namespace

SettingsRead read_settings(const Bytes& file) {
    keep::Lines lines;
    std::set<std::string> as_found;
    return read_full(file, &lines, &as_found);
}

// The faulty file that load() found, until it has been put aside. load() tries on its own thread, before there is a save;
// after that only the save worker has it.
struct SettingsFile::Faulty {
    bool to_put_aside = false;
    bool too_large = false;   // its bytes were never read: it is renamed (FIND-027)
    Bytes bytes;

    // Ok when the file is put aside, or there is none to put aside. `name` gets where it went.
    FileStatus put_aside(Files* files, const std::string& path, std::string* name) {
        if (!to_put_aside) return FileStatus::Ok;
        const std::string bad = free_bad_name(files, path);
        // A copy whose folder could not be flushed is there to be read. Taken for none, it would be made again under
        // the next name at every save.
        const FileStatus status =
            too_large ? files->rename(path, bad) : safe_write(files, bad, bytes, FolderFlush::Ignored);
        FileInfo info;
        const bool gone = status != FileStatus::Ok && too_large && files->info(path, &info) == FileStatus::NotFound;
        if (status != FileStatus::Ok && !gone) return status;
        if (!gone) *name = bad;   // else someone removed the file, and nothing is left to keep
        to_put_aside = false;
        bytes = Bytes();
        return FileStatus::Ok;
    }
};

struct SettingsFile::Saved {
    std::atomic<FileStatus> last{FileStatus::Ok};
};

SettingsFile::SettingsFile(Files* files, Executor* saves, std::string path)
    : files_(files), saves_(saves), path_(std::move(path)), faulty_(std::make_shared<Faulty>()),
      saved_(std::make_shared<Saved>()) {}

void SettingsFile::load() {
    kept_.clear();
    as_found_.clear();
    Bytes data;
    std::string why;
    const FileStatus status = read_limited(files_, path_, FileKind::Settings, &data, &why);
    // A file that is not there, or cannot be read, is no fault. One that is too large is, and none of it was read.
    SettingsRead read;
    read.fault = status == FileStatus::TooLarge;
    if (status == FileStatus::Ok) {
        keep::Lines lines;
        read = read_full(data, &lines, &as_found_);
        for (const keep::KeptLine& line : lines.kept) kept_.emplace_back(line.key, line.raw);
    }
    {
        std::lock_guard<std::mutex> hold(lock_);
        settings_ = read.settings;
    }
    fault_ = read.fault;
    notice_ = read.fault;
    bad_copy_.clear();
    faulty_ = std::make_shared<Faulty>();
    faulty_->to_put_aside = read.fault;
    faulty_->too_large = status == FileStatus::TooLarge;
    faulty_->bytes = std::move(data);
    faulty_->put_aside(files_, path_, &bad_copy_);   // if it fails, the first save tries again
}

bool SettingsFile::had_fault() const { return fault_; }
const std::string& SettingsFile::bad_copy() const { return bad_copy_; }

std::string SettingsFile::take_notice() {
    if (!notice_) return "";
    notice_ = false;
    return "MSG_SETTINGS_RESET";
}

// ---- The settings in force ---------------------------------------------------------------------------------------

const Settings& SettingsFile::settings() const { return settings_; }

Settings SettingsFile::copy() const {
    std::lock_guard<std::mutex> hold(lock_);
    return settings_;
}

Settings SettingsSource::get() const {
    if (file_ != nullptr) return file_->copy();
    if (fixed_ != nullptr) return *fixed_;
    return Settings();
}

// ---- Changing one, and writing the file --------------------------------------------------------------------------

bool SettingsFile::set(const std::string& key, const std::string& text) {
    Settings changed = settings_;
    if (!set_setting(&changed, key, text)) return false;
    {
        std::lock_guard<std::mutex> hold(lock_);
        settings_ = changed;
    }
    // From now on the line has the value in force, also where it was kept for a build with the part.
    as_found_.erase(key);
    bool listed = false;
    for (const auto& line : kept_) listed = listed || line.first == key;
    if (!listed) kept_.emplace_back(key, "");
    const std::string contents = file_text();
    Files* files = files_;
    const std::string path = path_;
    std::shared_ptr<Faulty> faulty = faulty_;
    std::shared_ptr<Saved> saved = saved_;
    saves_->post([files, path, contents, faulty, saved] {
        std::string name;
        const FileStatus aside = faulty->put_aside(files, path, &name);
        saved->last = aside == FileStatus::Ok ? safe_write(files, path, Bytes(contents.begin(), contents.end())) : aside;
    });
    return true;
}

// The lines in the order they were found; a setting changed for the first time comes at the end.
std::string SettingsFile::file_text() const {
    std::string text;
    for (const auto& line : kept_) {
        if (line.first.empty() || as_found_.count(line.first) != 0) {
            text += line.second;
        } else {
            text += line.first + " = " + setting_text(settings_, line.first);
        }
        text += '\n';
    }
    return text;
}

FileStatus SettingsFile::last_save() const { return saved_->last; }

}  // namespace spz
