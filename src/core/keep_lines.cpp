// SPDX-License-Identifier: GPL-3.0-or-later
// The form settings.ini and state.ini share (keep_lines.h).
//
// A person may have edited the file, or a newer version of the app may have written it. So a line is only dropped when
// it is a fault, and everything else the app does not understand is carried along to the next save. A key given twice is
// a fault, but not a line lost to the reader: its last value counts, at the place of its first line (FIND-021).
#include "keep_lines.h"

#include "spz/text.h"

namespace spz::keep {

using text::trim;

Lines read_lines(const Bytes& file, FileKind kind, const std::set<std::string>& known) {
    Lines result;
    if (file.size() > size_limit(kind) ||
        !text::is_valid_utf8(reinterpret_cast<const char*>(file.data()), file.size())) {
        result.used = false;
        result.fault = true;
        return result;
    }
    std::set<std::string> seen;
    for (const std::string& raw : split_lines(file)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#') {
            result.kept.push_back({"", raw});
            continue;
        }
        const std::size_t equals = line.find('=');
        const std::string key = equals == std::string::npos ? "" : trim(line.substr(0, equals));
        if (key.empty()) {
            result.fault = true;    // not key = value: dropped, so that what the app writes has no fault
            continue;
        }
        const std::string value = trim(line.substr(equals + 1));
        if (known.count(key) == 0) {
            result.kept.push_back({"", raw});
            continue;
        }
        if (!seen.insert(key).second) {
            result.fault = true;    // a known key given twice: the last line wins (FIND-021)
            for (auto& pair : result.values) {
                if (pair.first == key) pair.second = value;
            }
            continue;
        }
        result.values.emplace_back(key, value);
        result.kept.push_back({key, raw});
    }
    return result;
}

bool fits_a_line(const std::string& value) {
    for (const char c : value) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F) return false;
    }
    if (!value.empty() && (value.front() == ' ' || value.back() == ' ')) return false;
    return text::is_valid_utf8(value);
}

int small_number(const std::string& text, std::size_t digits) {
    if (text.empty() || text.size() > digits) return -1;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return -1;
        value = value * 10 + (c - '0');
    }
    return value;
}

bool on_off(const std::string& text, bool* out) {
    if (text == "on") {
        *out = true;
        return true;
    }
    if (text == "off") {
        *out = false;
        return true;
    }
    return false;
}

}  // namespace spz::keep
