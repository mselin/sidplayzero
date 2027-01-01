// SPDX-License-Identifier: GPL-3.0-or-later
// The tunes of a JSidplay2 ".json" playlist (SPEC-176).
//
// A reader of just as much JSON as that takes, in place of a library: the file comes from outside and the format is
// small. It keeps the names and skips everything else, but reads what it skips well enough to know where it ends, so a
// file that is not JSON is refused. Values within values are followed to a fixed depth, so that no file can use up the
// stack.
#include "json_names.h"

#include <cstdint>
#include <cstdlib>

#include "spz/text.h"

namespace spz {

namespace {

const int kDeepest = 64;   // values within values

// Each function reads one thing from where the last one stopped, and is false if it is not there.
class JsonReader {
public:
    explicit JsonReader(const Bytes& file) : data_(file) {}

    bool array_of_objects(std::vector<std::string>* names) {
        space();
        if (!eat('[')) return false;
        space();
        if (eat(']')) return end();
        do {
            space();
            if (!object(names)) return false;
            space();
        } while (eat(','));
        return eat(']') && end();
    }

private:
    bool object(std::vector<std::string>* names) {
        if (!eat('{')) return false;
        space();
        if (eat('}')) return true;
        std::string filename;
        do {
            std::string key;
            if (!member_key(&key)) return false;
            const bool is_name = key == "filename" && next_is('"');
            if (is_name ? !string(&filename) : !skip_value(0)) return false;
            space();
        } while (eat(','));
        if (!eat('}')) return false;
        if (!filename.empty()) names->push_back(filename);
        return true;
    }

    // A member's name and the colon, up to its value.
    bool member_key(std::string* key) {
        space();
        if (!string(key)) return false;
        space();
        if (!eat(':')) return false;
        space();
        return true;
    }

    bool string(std::string* out) {
        if (!eat('"')) return false;
        out->clear();
        while (at_ < data_.size()) {
            const char c = static_cast<char>(data_[at_++]);
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                *out += c;
            } else if (!escaped(out)) {
                return false;
            }
        }
        return false;
    }

    // What follows a backslash.
    bool escaped(std::string* out) {
        if (at_ >= data_.size()) return false;
        const char c = static_cast<char>(data_[at_++]);
        switch (c) {
            case '"':
            case '\\':
            case '/': *out += c; return true;
            case 'b': *out += '\b'; return true;
            case 'f': *out += '\f'; return true;
            case 'n': *out += '\n'; return true;
            case 'r': *out += '\r'; return true;
            case 't': *out += '\t'; return true;
            case 'u': return code_point(out);
            default: return false;
        }
    }

    // The digits after "\u". A character past U+FFFF is written as two of them, a surrogate pair; half a pair is no
    // character, and U+FFFD stands for it.
    bool code_point(std::string* out) {
        std::uint32_t code = 0;
        if (!hex4(&code)) return false;
        const bool high = code >= 0xD800 && code <= 0xDBFF;
        if (high && at_ + 1 < data_.size() && data_[at_] == '\\' && data_[at_ + 1] == 'u') {
            at_ += 2;
            std::uint32_t low = 0;
            if (!hex4(&low)) return false;
            const bool pair = low >= 0xDC00 && low <= 0xDFFF;
            code = pair ? 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
        } else if (code >= 0xD800 && code <= 0xDFFF) {
            code = 0xFFFD;
        }
        text::put_utf8(code, out);
        return true;
    }

    bool hex4(std::uint32_t* out) {
        if (at_ + 4 > data_.size()) return false;
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const int digit = text::hex_value(static_cast<char>(data_[at_ + static_cast<std::size_t>(i)]));
            if (digit < 0) return false;
            value = value * 16 + static_cast<std::uint32_t>(digit);
        }
        at_ += 4;
        *out = value;
        return true;
    }
    bool skip_value(int depth) {
        if (depth > kDeepest || at_ >= data_.size()) return false;
        if (next_is('"')) {
            std::string ignored;
            return string(&ignored);
        }
        if (eat('{')) return skip_rest('}', depth);
        if (eat('[')) return skip_rest(']', depth);
        return skip_word();
    }

    // The rest of an object or an array, after the bracket that opens it.
    bool skip_rest(char close, int depth) {
        space();
        if (eat(close)) return true;
        do {
            space();
            std::string key;
            if (close == '}' && !member_key(&key)) return false;
            if (!skip_value(depth + 1)) return false;
            space();
        } while (eat(','));
        return eat(close);
    }

    // A number, true, false or null: first the characters such a value is made of, then whether they make one.
    bool skip_word() {
        const std::size_t begin = at_;
        while (at_ < data_.size()) {
            const char c = static_cast<char>(data_[at_]);
            const bool part = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '+' || c == '.' ||
                              c == 'E';
            if (!part) break;
            ++at_;
        }
        if (at_ == begin) return false;
        const std::string word(reinterpret_cast<const char*>(data_.data()) + begin, at_ - begin);
        if (word == "true" || word == "false" || word == "null") return true;
        char* end = nullptr;
        std::strtod(word.c_str(), &end);
        return end != nullptr && *end == '\0' && (word[0] == '-' || (word[0] >= '0' && word[0] <= '9'));
    }

    void space() {
        while (next_is(' ') || next_is('\t') || next_is('\n') || next_is('\r')) ++at_;
    }
    bool next_is(char c) const { return at_ < data_.size() && data_[at_] == static_cast<std::uint8_t>(c); }
    bool eat(char c) {
        if (!next_is(c)) return false;
        ++at_;
        return true;
    }
    bool end() {
        space();
        return at_ == data_.size();
    }

    const Bytes& data_;
    std::size_t at_ = 0;
};

}  // namespace

bool read_json_filenames(const Bytes& file, std::vector<std::string>* names) {
    return JsonReader(file).array_of_objects(names);
}

}  // namespace spz
