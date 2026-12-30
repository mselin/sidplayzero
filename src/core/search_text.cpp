// SPDX-License-Identifier: GPL-3.0-or-later
// Search text (SPEC-160): what a tune's path, title, author and released line are made into, so that a search finds
// "Hülsbeck" for "hulsbeck". A query goes through the same function (SPEC-162), so whatever is decided here is
// decided for both sides, and comparing the two is then a plain comparison of bytes.
//
// The result is words with one space between them, and that is all of its structure. A search relies on it: a word
// starts at the beginning, or after a space.
//
// The letters are a table in this file, for the scripts that HVSC's credits are written in. A Unicode library would
// know them all, but it is a large thing to carry for this. A letter the table does not know is kept as it is, and
// is found by typing it.
#include <cstdint>

#include "spz/index.h"
#include "spz/text.h"

namespace spz {

using text::put_utf8;

namespace {
void fold_into(const std::string& text, std::string* out);
std::string tidy_spaces(const std::string& text);
}  // namespace

std::string search_text(const std::string& path, const std::string& title, const std::string& author,
                        const std::string& released) {
    std::string raw;
    raw.reserve(path.size() + title.size() + author.size() + released.size() + 4);
    fold_into(path, &raw);
    raw.push_back(' ');
    fold_into(title, &raw);
    raw.push_back(' ');
    fold_into(author, &raw);
    raw.push_back(' ');
    fold_into(released, &raw);
    return tidy_spaces(raw);
}

// ---- One character at a time -------------------------------------------------------------------------------------

namespace {

const char* latin_letter(std::uint32_t c);

// Decodes the UTF-8 character at text[i]: its code point and length. A byte that starts no valid
// character gives length 1 and code point 0xFFFD.
std::uint32_t decode(const std::string& text, std::size_t i, std::size_t* length) {
    std::uint32_t code = 0;
    *length = text::utf8_char(text, i, &code);
    if (*length > 0) return code;
    *length = 1;
    return 0xFFFD;
}

bool between(std::uint32_t c, std::uint32_t first, std::uint32_t last) { return c >= first && c <= last; }

void fold_ascii(std::uint32_t c, std::string* out) {
    if (between(c, 'A', 'Z')) out->push_back(static_cast<char>(c - 'A' + 'a'));
    else if (between(c, 'a', 'z') || between(c, '0', '9')) out->push_back(static_cast<char>(c));
    else out->push_back(' ');
}

void fold_latin(std::uint32_t c, std::string* out) {
    const char* folded = latin_letter(c);
    if (folded == nullptr) put_utf8(c, out);
    else if (*folded == '\0') out->push_back(' ');
    else out->append(folded);
}

// Combining accents, variation selectors and joiners: they belong to the letter before them, and go without a trace.
bool is_mark(std::uint32_t c) {
    return between(c, 0x300, 0x36F) || between(c, 0xFE00, 0xFE0F) || c == 0x200B || c == 0x200D;
}

// Punctuation, symbols and pictures above ASCII, by their blocks.
bool is_no_letter(std::uint32_t c) {
    return c < 0xC0 || between(c, 0x2B0, 0x2FF) || between(c, 0x2000, 0x2BFF) || between(c, 0x3000, 0x303F) ||
           between(c, 0xE000, 0xF8FF) || between(c, 0xFE10, 0xFE6F) || between(c, 0xFF00, 0xFF65) || c >= 0xFFF0 ||
           c == 0x37E || c == 0x387;
}

// Greek and Cyrillic capitals in lower case; any other letter as it is.
std::uint32_t lower_case(std::uint32_t c) {
    if (between(c, 0x391, 0x3A9) && c != 0x3A2) return c + 0x20;
    if (between(c, 0x410, 0x42F)) return c + 0x20;
    if (between(c, 0x400, 0x40F)) return c + 0x50;
    return c;
}

// Adds `text` to `out` as search text. Spaces are not yet collapsed.
void fold_into(const std::string& text, std::string* out) {
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t length;
        const std::uint32_t c = decode(text, i, &length);
        i += length;
        if (c < 0x80) fold_ascii(c, out);
        else if (between(c, 0xC0, 0x24F)) fold_latin(c, out);
        else if (is_mark(c)) continue;
        else if (between(c, 0xFF10, 0xFF19)) out->push_back(static_cast<char>('0' + (c - 0xFF10)));   // full-width
        else if (between(c, 0xFF21, 0xFF3A)) out->push_back(static_cast<char>('a' + (c - 0xFF21)));
        else if (between(c, 0xFF41, 0xFF5A)) out->push_back(static_cast<char>('a' + (c - 0xFF41)));
        else if (is_no_letter(c)) out->push_back(' ');
        else put_utf8(lower_case(c), out);
    }
}

// Collapses runs of spaces to one, and drops spaces at either end.
std::string tidy_spaces(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (const char c : text) {
        if (c == ' ') {
            space = !out.empty();
        } else {
            if (space) out.push_back(' ');
            space = false;
            out.push_back(c);
        }
    }
    return out;
}

// ---- The accented Latin letters ----------------------------------------------------------------------------------

// What each of U+00C0 to U+024F becomes: its base letters in lower case; "" for a character that is no letter
// (a space); nullptr for a letter that is kept as it is.
const char* const kLatinFold[0x250 - 0xC0] = {
    "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e",
    "i", "i", "i", "i", "d", "n", "o", "o", "o", "o", "o", "",
    "o", "u", "u", "u", "u", "y", "th", "ss", "a", "a", "a", "a",
    "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
    "d", "n", "o", "o", "o", "o", "o", "", "o", "u", "u", "u",
    "u", "y", "th", "y", "a", "a", "a", "a", "a", "a", "c", "c",
    "c", "c", "c", "c", "c", "c", "d", "d", "d", "d", "e", "e",
    "e", "e", "e", "e", "e", "e", "e", "e", "g", "g", "g", "g",
    "g", "g", "g", "g", "h", "h", "h", "h", "i", "i", "i", "i",
    "i", "i", "i", "i", "i", "i", "ij", "ij", "j", "j", "k", "k",
    "k", "l", "l", "l", "l", "l", "l", "l", "l", "l", "l", "n",
    "n", "n", "n", "n", "n", "n", "n", "n", "o", "o", "o", "o",
    "o", "o", "oe", "oe", "r", "r", "r", "r", "r", "r", "s", "s",
    "s", "s", "s", "s", "s", "s", "t", "t", "t", "t", "t", "t",
    "u", "u", "u", "u", "u", "u", "u", "u", "u", "u", "u", "u",
    "w", "w", "y", "y", "y", "z", "z", "z", "z", "z", "z", "s",
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "f", nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "o", "o", nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "u",
    "u", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "dz", "dz", "dz", "lj",
    "lj", "lj", "nj", "nj", "nj", "a", "a", "i", "i", "o", "o", "u",
    "u", "u", "u", "u", "u", "u", "u", "u", "u", nullptr, "a", "a",
    "a", "a", nullptr, nullptr, nullptr, nullptr, "g", "g", "k", "k", "o", "o",
    "o", "o", nullptr, nullptr, "j", "dz", "dz", "dz", "g", "g", nullptr, nullptr,
    "n", "n", "a", "a", nullptr, nullptr, nullptr, nullptr, "a", "a", "a", "a",
    "e", "e", "e", "e", "i", "i", "i", "i", "o", "o", "o", "o",
    "r", "r", "r", "r", "u", "u", "u", "u", "s", "s", "t", "t",
    nullptr, nullptr, "h", "h", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "a", "a",
    "e", "e", "o", "o", "o", "o", "o", "o", "o", "o", "y", "y",
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr,
};

const char* latin_letter(std::uint32_t c) { return kLatinFold[c - 0xC0]; }

}  // namespace

}  // namespace spz
