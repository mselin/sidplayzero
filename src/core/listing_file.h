// SPDX-License-Identifier: GPL-3.0-or-later
// The layout of listing.bin, the file of the listing (SPEC-142): what listing_build.cpp writes and listing.cpp
// reads. Only those two include this.
//
// The file is made to be mapped and asked, not loaded: every record of a kind has the same size, and refers to
// what has not by a number, so that any of them is found by reckoning. HVSC has some sixty thousand tunes, and a
// question touches a few pages of them. Nothing else reads the file, so it may change with the app: a file
// that begins with another name than kMagic is not opened, and is built again.
//
// All numbers are little-endian. The parts follow one another without a gap:
//   header, 64 bytes:
//      0  "SPZLIST1"
//      8  u64  the database's size          16  i64  its modification time, seconds
//     24  i32  and nanoseconds              28  u32  T, the number of tunes
//     32  u32  F, folders, the root first   36  u32  L, lengths
//     40  u32  C, entries of the child table  44  u32  S, bytes of text
//     48  u64  the file's whole size        56  u64  0
//   T tune records, 32 bytes each, in the order of SPEC-042:
//     u32 path (offset in the text), u16 its length, u16 where its name starts in it,
//     u32 first length, u32 number of lengths, 16 bytes of MD5
//   F folder records, 32 bytes each, the root first and then in the order of SPEC-042 (each folder before
//   what it holds); "where each folder starts":
//     u32 path ("" for the root, else "/A/B"), u32 its length, u32 first child, u32 number of children,
//     u32 first tune, u32 number of tunes, 8 bytes of 0
//   C u32: the folders' child folders, each folder's together and in order
//   L u32: the lengths in milliseconds
//   T u32: the tunes by path, in plain byte order
//   F u32: the folders by path, in plain byte order
//   T u32: the tunes by MD5, and in listing order for one MD5
//   S bytes of text
#pragma once

#include <cstddef>
#include <cstdint>

#include "spz/text.h"

namespace spz::listing_file {

inline constexpr char kMagic[8] = {'S', 'P', 'Z', 'L', 'I', 'S', 'T', '1'};
inline constexpr std::size_t kHeaderSize = 64;
inline constexpr std::size_t kTuneRecord = 32;
inline constexpr std::size_t kFolderRecord = 32;

// How many there are of each thing, as the header says it, and where each part starts, which follows from that.
// The places are 64-bit numbers: a damaged header may name any counts, and their sum must not wrap round to
// something that looks right.
struct Layout {
    Layout() = default;
    Layout(std::uint32_t tune_count, std::uint32_t folder_count, std::uint32_t length_count, std::uint32_t child_count,
           std::uint32_t text_bytes)
        : tunes(tune_count), folders(folder_count), lengths(length_count), children(child_count), text_size(text_bytes) {
        folders_at = tunes_at + std::uint64_t{kTuneRecord} * tunes;
        children_at = folders_at + std::uint64_t{kFolderRecord} * folders;
        lengths_at = children_at + std::uint64_t{4} * children;
        by_path_at = lengths_at + std::uint64_t{4} * lengths;
        folders_by_path_at = by_path_at + std::uint64_t{4} * tunes;
        by_md5_at = folders_by_path_at + std::uint64_t{4} * folders;
        text_at = by_md5_at + std::uint64_t{4} * tunes;
        file_size = text_at + text_size;
    }

    std::uint32_t tunes = 0, folders = 0, lengths = 0, children = 0, text_size = 0;
    std::uint64_t tunes_at = kHeaderSize, folders_at = 0, children_at = 0, lengths_at = 0, by_path_at = 0,
                  folders_by_path_at = 0, by_md5_at = 0, text_at = 0, file_size = 0;
};

// 32 hexadecimal digits as the 16 bytes of an MD5. False if any of them is not a hexadecimal digit.
inline bool md5_bytes(const char* digits, std::uint8_t out[16]) {
    for (int i = 0; i < 16; ++i) {
        const int high = text::hex_value(digits[2 * i]), low = text::hex_value(digits[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<std::uint8_t>(high * 16 + low);
    }
    return true;
}

}  // namespace spz::listing_file
