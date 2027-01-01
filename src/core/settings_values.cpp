// SPDX-License-Identifier: GPL-3.0-or-later
// The settings one by one (SPEC-130): their keys, the values each may have, and how a value is written.
//
// The specification has a table of them, and so has this file: a row for each key, with the part it needs and the two
// ways between its value and its text. What is written can be read back, because both ways stand side by side. A new
// setting is a field of Settings (spz/settings.h) and a row here.
#include "settings_values.h"

#include <cstddef>
#include <vector>

#include "keep_lines.h"
#include "spz/settings_file.h"
#include "spz/text.h"

#ifndef SPZ_PART_MODES
#define SPZ_PART_MODES 1
#endif
#ifndef SPZ_PART_SHUFFLE
#define SPZ_PART_SHUFFLE 1
#endif
#ifndef SPZ_PART_RATE
#define SPZ_PART_RATE 1
#endif
#ifndef SPZ_PART_FORCE
#define SPZ_PART_FORCE 1
#endif
#ifndef SPZ_PART_ROMS
#define SPZ_PART_ROMS 1
#endif
#ifndef SPZ_PART_RESUME
#define SPZ_PART_RESUME 1
#endif
#ifndef SPZ_PART_SCREEN_OFF
#define SPZ_PART_SCREEN_OFF 1
#endif
#ifndef SPZ_PART_DOWNLOAD_ALL
#define SPZ_PART_DOWNLOAD_ALL 1
#endif

namespace spz {

namespace {

// ---- Values that are one of a few words --------------------------------------------------------------------------

template <typename Value>
struct Word {
    const char* text;
    Value value;
};

const Word<EngineChoice> kEngines[] = {
    {"auto", EngineChoice::Auto}, {"accurate", EngineChoice::Accurate}, {"light", EngineChoice::Light}};
const Word<int> kSampleRates[] = {{"44100", 44100}, {"48000", 48000}};
const Word<WhenSongEnds> kWhenSongEnds[] = {{"subtunes", WhenSongEnds::Subtunes},
                                            {"next_tune", WhenSongEnds::NextTune},
                                            {"repeat", WhenSongEnds::Repeat},
                                            {"stop", WhenSongEnds::Stop}};
const Word<SidModel> kSidModels[] = {
    {"auto", SidModel::FromTune}, {"6581", SidModel::Mos6581}, {"8580", SidModel::Mos8580}};
const Word<C64Clock> kClocks[] = {{"auto", C64Clock::FromTune}, {"pal", C64Clock::Pal}, {"ntsc", C64Clock::Ntsc}};

template <typename Value, std::size_t N>
bool set_word(const Word<Value> (&words)[N], const std::string& text, Value* out) {
    for (const Word<Value>& word : words) {
        if (text != word.text) continue;
        *out = word.value;
        return true;
    }
    return false;
}

template <typename Value, std::size_t N>
std::string word_for(const Word<Value> (&words)[N], Value value) {
    for (const Word<Value>& word : words) {
        if (word.value == value) return word.text;
    }
    return words[0].text;
}

std::string on_off_text(bool on) { return on ? "on" : "off"; }

// ---- Values with a rule of their own -----------------------------------------------------------------------------

bool is_https(const std::string& text) {
    const std::string scheme = "https://";
    return text.size() > scheme.size() && text.compare(0, scheme.size(), scheme) == 0 &&
           text.find(' ') == std::string::npos && keep::fits_a_line(text);
}

// "m:ss" from 0:05 to 59:59, or "0"; in seconds, or -1.
int length_seconds(const std::string& text) {
    if (text == "0") return 0;
    const std::size_t colon = text.find(':');
    if (colon == std::string::npos) return -1;
    const int minutes = text::small_number(text.substr(0, colon), 2);
    const std::string second_text = text.substr(colon + 1);
    const int seconds = second_text.size() == 2 ? text::small_number(second_text, 2) : -1;
    if (minutes < 0 || seconds < 0 || seconds > 59) return -1;
    const int total = minutes * 60 + seconds;
    return total >= 5 && total <= 59 * 60 + 59 ? total : -1;
}

std::string length_text(int seconds) {
    if (seconds <= 0) return "0";
    const int rest = seconds % 60;
    return std::to_string(seconds / 60) + (rest < 10 ? ":0" : ":") + std::to_string(rest);
}

bool set_text(bool allowed, const std::string& text, std::string* out) {
    if (allowed) *out = text;
    return allowed;
}

bool set_number(bool allowed, int number, int* out) {
    if (allowed) *out = number;
    return allowed;
}

// A path to a file, or nothing.
bool set_rom(const std::string& text, std::string* out) { return set_text(keep::fits_a_line(text), text, out); }

bool set_screen_off(const std::string& text, int* out) {
    const int seconds = text::small_number(text, 4);
    return set_number(seconds == 0 || (seconds >= 10 && seconds <= 3600), seconds, out);
}

// ---- The table ---------------------------------------------------------------------------------------------------

struct Row {
    const char* key;
    bool built;   // whether the part its values belong to is in this build
    bool (*set)(Settings*, const std::string&);
    std::string (*text)(const Settings&);
};

using S = Settings;
using Text = std::string;

const Row kRows[] = {
    {"collection", true,
     [](S* s, const Text& t) { return set_text(!t.empty() && keep::fits_a_line(t), t, &s->collection); },
     [](const S& s) { return s.collection; }},
    {"engine", true, [](S* s, const Text& t) { return set_word(kEngines, t, &s->engine); },
     [](const S& s) { return word_for(kEngines, s.engine); }},
    {"sample_rate", SPZ_PART_RATE != 0, [](S* s, const Text& t) { return set_word(kSampleRates, t, &s->sample_rate); },
     [](const S& s) { return std::to_string(s.sample_rate); }},
    {"when_song_ends", SPZ_PART_MODES != 0,
     [](S* s, const Text& t) { return set_word(kWhenSongEnds, t, &s->when_song_ends); },
     [](const S& s) { return word_for(kWhenSongEnds, s.when_song_ends); }},
    {"repeat_all", SPZ_PART_MODES != 0, [](S* s, const Text& t) { return keep::on_off(t, &s->repeat_all); },
     [](const S& s) { return on_off_text(s.repeat_all); }},
    {"shuffle", SPZ_PART_SHUFFLE != 0, [](S* s, const Text& t) { return keep::on_off(t, &s->shuffle); },
     [](const S& s) { return on_off_text(s.shuffle); }},
    {"default_length", true,
     [](S* s, const Text& t) { return set_number(length_seconds(t) >= 0, length_seconds(t), &s->default_length_s); },
     [](const S& s) { return length_text(s.default_length_s); }},
    {"sid_model", SPZ_PART_FORCE != 0, [](S* s, const Text& t) { return set_word(kSidModels, t, &s->sid_model); },
     [](const S& s) { return word_for(kSidModels, s.sid_model); }},
    {"clock", SPZ_PART_FORCE != 0, [](S* s, const Text& t) { return set_word(kClocks, t, &s->clock); },
     [](const S& s) { return word_for(kClocks, s.clock); }},
    {"rom_kernal", SPZ_PART_ROMS != 0, [](S* s, const Text& t) { return set_rom(t, &s->rom_kernal); },
     [](const S& s) { return s.rom_kernal; }},
    {"rom_basic", SPZ_PART_ROMS != 0, [](S* s, const Text& t) { return set_rom(t, &s->rom_basic); },
     [](const S& s) { return s.rom_basic; }},
    {"rom_chargen", SPZ_PART_ROMS != 0, [](S* s, const Text& t) { return set_rom(t, &s->rom_chargen); },
     [](const S& s) { return s.rom_chargen; }},
    {"resume_on_start", SPZ_PART_RESUME != 0,
     [](S* s, const Text& t) { return keep::on_off(t, &s->resume_on_start); },
     [](const S& s) { return on_off_text(s.resume_on_start); }},
    {"screen_off_after", SPZ_PART_SCREEN_OFF != 0,
     [](S* s, const Text& t) { return set_screen_off(t, &s->screen_off_after_s); },
     [](const S& s) { return std::to_string(s.screen_off_after_s); }},
    {"url_files", true, [](S* s, const Text& t) { return set_text(is_https(t), t, &s->url_files); },
     [](const S& s) { return s.url_files; }},
    {"url_archive", SPZ_PART_DOWNLOAD_ALL != 0,
     [](S* s, const Text& t) {
         return set_text(is_https(t) && t.find("{release}") != Text::npos, t, &s->url_archive);
     },
     [](const S& s) { return s.url_archive; }},
};

const Row* row_of(const std::string& key) {
    for (const Row& row : kRows) {
        if (key == row.key) return &row;
    }
    return nullptr;
}

}  // namespace

// ---- What the rest asks of it ------------------------------------------------------------------------------------

const std::vector<std::string>& setting_keys() {
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> all;
        for (const Row& row : kRows) all.push_back(row.key);
        return all;
    }();
    return keys;
}

std::string setting_text(const Settings& settings, const std::string& key) {
    const Row* row = row_of(key);
    return row == nullptr ? "" : row->text(settings);
}

bool set_setting(Settings* settings, const std::string& key, const std::string& text) {
    return keep::part_built(key, text) && keep::set_by_table(settings, key, text);
}

namespace keep {

bool set_by_table(Settings* settings, const std::string& key, const std::string& text) {
    const Row* row = row_of(key);
    return row != nullptr && row->set(settings, text);
}

bool part_built(const std::string& key, const std::string& text) {
    const Row* row = row_of(key);
    return row == nullptr || row->built || text == row->text(Settings());
}

}  // namespace keep

}  // namespace spz
