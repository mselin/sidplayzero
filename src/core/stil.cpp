// SPDX-License-Identifier: GPL-3.0-or-later
// Notes from STIL (SPEC-097): the entry DOCUMENTS/STIL.txt has for a tune, read with the limits of SPEC-204.
//
// The file is read through from the top for every tune asked about. It is a few megabytes, the panel is opened now
// and then, and the quick worker does it: a table of where each entry starts would be one more file to keep true.
//
// The text is Latin-1 and stays so until the end. The path is compared as bytes: an HVSC path is ASCII.
#include "spz/stil.h"

#include <cstdint>
#include <vector>

#include "spz/limits.h"
#include "spz/text.h"
#include "spz/types.h"

namespace spz {

const char* const kNoNotes = "No notes for this tune";

// ---- The lines of the file ---------------------------------------------------------------------------------------

namespace {

// The lines of the file, one at a time: a line ends at LF, with a CR before it dropped; a zero byte ends
// its line, and a line is cut at 4,096 bytes, the rest of it dropped in both cases.
class Lines {
public:
    explicit Lines(const Bytes& bytes) : bytes_(bytes) {}

    bool next(std::string* line) {
        if (at_ >= bytes_.size()) return false;
        std::size_t end = at_;
        while (end < bytes_.size() && bytes_[end] != '\n') ++end;
        std::size_t stop = at_;
        while (stop < end && bytes_[stop] != 0 && stop - at_ < kLineLimit) ++stop;
        if (stop == end && stop > at_ && bytes_[stop - 1] == '\r') --stop;
        line->assign(reinterpret_cast<const char*>(bytes_.data()) + at_, stop - at_);
        at_ = end + 1;
        return true;
    }

private:
    const Bytes& bytes_;
    std::size_t at_ = 0;
};

// The subtune of a line of the form "(#n)", or 0 if the line is not of that form.
int subtune_line(const std::string& line) {
    std::size_t end = line.size();
    while (end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t')) --end;
    if (end < 4 || line[0] != '(' || line[1] != '#' || line[end - 1] != ')') return 0;
    int number = 0;
    for (std::size_t i = 2; i + 1 < end; ++i) {
        if (line[i] < '0' || line[i] > '9') return 0;
        number = number * 10 + (line[i] - '0');
        if (number > 100000) return 0;
    }
    return number;
}

// ---- The entry of a tune -----------------------------------------------------------------------------------------

// The lines to show, for the file and for the subtune. None if STIL has no entry for the path.
std::vector<std::string> lines_about(const std::string& path, int subtune, const Bytes& bytes) {
    std::vector<std::string> kept;
    Lines lines(bytes);
    std::string line;
    bool inside = false;   // in an entry, between its path's line and the empty line after it
    bool ours = false;     // and that entry is the tune's
    int part = 0;          // the subtune the lines are about now; 0 for the file
    while (lines.next(&line)) {
        if (!inside) {
            inside = !line.empty() && line[0] == '/';
            ours = inside && line == path;
        } else if (line.empty()) {
            if (ours) break;
            inside = false;
        } else if (ours) {
            const int number = subtune_line(line);
            if (number > 0) part = number;
            else if (part == 0 || part == subtune) kept.push_back(line);
        }
    }
    return kept;
}

StilNotes none(const std::string& notice = "") {
    StilNotes notes;
    notes.text = kNoNotes;
    notes.notice = notice;
    return notes;
}

}  // namespace

StilNotes stil_notes(Files* files, const std::string& stil_file, const std::string& path, int subtune) {
    if (files == nullptr) return none();
    Bytes bytes;
    const FileStatus status = files->read(stil_file, kStilSizeLimit, &bytes);
    if (status == FileStatus::TooLarge) return none("MSG_FILE_TOO_LARGE");
    if (status != FileStatus::Ok || path.empty()) return none();
    const std::vector<std::string> kept = lines_about(path, subtune, bytes);
    if (kept.empty()) return none();

    StilNotes notes;
    notes.found = true;
    std::string text;
    for (const std::string& line : kept) {
        if (&line != &kept.front()) text += '\n';
        text += line;
    }
    notes.text = text::latin1_to_utf8(text);
    return notes;
}

}  // namespace spz
