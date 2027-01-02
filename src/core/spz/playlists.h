// SPDX-License-Identifier: GPL-3.0-or-later
// The playlists (SPEC-170 to SPEC-173, part `playlists`): the files of the playlists folder, and
// everything the Playlists and Playlist screens and the "Add" key do to them. Every change is saved at
// once, through SPEC-132's safe write.
//
// Nothing here starts a thread or draws. The app calls it where SPEC-022 says files are read and
// written, and shows the messages it returns.
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "spz/files.h"
#include "spz/playlist.h"
#include "spz/playlist_resolve.h"
#include "spz/types.h"

namespace spz {

// What an action on the lists came to. `message` is an identifier of SPEC-116, or "" when there is
// nothing to say, and `about` is what message_words() fills in:
//     MSG_ADDED          name: the playlist's name
//     MSG_EXPORTED       path: the file written
//     MSG_FETCHED_SOME   n: tunes fetched; m: absent entries that remain, "0" when none
struct ListsResult {
    bool ok = false;
    std::string message;
    std::map<std::string, std::string> about;
};

// A row of the Playlists screen (SPEC-172).
struct PlaylistSummary {
    std::string name;
    int entries = 0;
    bool favourites = false;   // the one that cannot be renamed or deleted (SPEC-171)
};

// A row of the Playlist screen (SPEC-172).
struct PlaylistRow {
    std::string text;          // the title, or the file's name when the title is not known
    int subtune = 0;           // the subtune number, if the entry has one; else 0
    Found found = Found::Missing;   // the mark: absent or missing (SPEC-173)
};

class Playlists {
public:
    // `folder` is the playlists folder of SPEC-134; it is made when first written to. `resolver` finds
    // each entry's tune (SPEC-173) and says what the file is to hold of it (SPEC-170).
    Playlists(Files* files, const std::string& folder, const EntryResolver* resolver);

    // A playlist whose file has more than kPlaylistEntryLimit entries holds the first of them, and every
    // change to it but remove() gives MSG_LIST_CUT and changes nothing (FIND-045).

    // Reads every ".m3u8" file of the folder. "Favourites" is there afterwards whether a file gave it or
    // not (SPEC-171). Call it once, before anything else.
    void load();

    // The playlists with their numbers of entries: Favourites first.
    std::vector<PlaylistSummary> list() const;
    // The playlist of that name, or null. The pointer holds until the next change.
    const Playlist* find(const std::string& name) const;
    // The full path of a playlist's file (SPEC-170), "" if there is no such playlist.
    std::string file_of(const std::string& name) const;

    // "New": an empty playlist. The name must pass is_playlist_name() and differ from every other
    // playlist's name without regard to case, "Favourites" among them: else nothing is made, and a name
    // that is taken gives MSG_NAME_TAKEN.
    ListsResult create(const std::string& name);
    // A new playlist holding these entries, for an import (SPEC-175). The same rules for the name.
    ListsResult create(const std::string& name, const std::vector<PlaylistEntry>& entries);
    // "Rename": the same rules for the new name. The file's name follows the playlist's. Not Favourites.
    ListsResult rename(const std::string& name, const std::string& new_name);
    // "Delete", once the user has said yes: the playlist and its file. Not Favourites.
    ListsResult remove(const std::string& name);

    // "Add": puts the entry at the end and gives MSG_ADDED. An entry that is already there, the same
    // tune with the same subtune number or the same lack of one, adds nothing and gives
    // MSG_ALREADY_THERE. What the file says of the tune comes from the resolver's facts().
    ListsResult add(const std::string& name, const Entry& entry);
    // "Remove": takes out the entry at `index`, counted from 0.
    ListsResult remove_entry(const std::string& name, std::size_t index);
    // "Up" and "Down": moves the entry at `index` one place, towards the start with `by` -1 and towards
    // the end with +1. At either end it stays, and that is no fault.
    ListsResult move_entry(const std::string& name, std::size_t index, int by);

    // The rows of the Playlist screen, in order.
    std::vector<PlaylistRow> rows(const std::string& name) const;
    // The queue played from this playlist (SPEC-062): its entries in order, with the subtune numbers the
    // playlist has, each at the path its tune is found at now (SPEC-173). A missing entry is in it too.
    std::vector<Entry> queue(const std::string& name) const;

private:
    struct Stored {
        Playlist list;
        std::string file;   // the name of its file, in the folder
        bool cut = false;   // the file holds more entries than were read, and is not to be written over
    };

    void load_file(const std::string& file);
    // The playlist of that name, or null. The pointer holds until a playlist is made or deleted.
    const Stored* stored(const std::string& name) const;
    Stored* stored(const std::string& name);
    // Whether a name is another playlist's than `except`, without regard to case, or is "Favourites".
    bool is_taken(const std::string& name, const Stored* except) const;
    // The file name SPEC-170 gives a name, with " 2", " 3" and so on added while another playlist than
    // `except`, or anything in the folder, has it. "" when no name can be had: nothing is to be saved then.
    std::string free_file_name(const std::string& name, const Stored* except) const;
    std::string path_of(const std::string& file) const;
    bool are_one_file(const std::string& a, const std::string& b) const;

    // Writes a playlist to its file through SPEC-132's safe write, its paths corrected.
    FileStatus save(Stored* changed);
    // save(), and `take_back` if it fails.
    ListsResult save_or(Stored* changed, const std::function<void()>& take_back);
    // Where an entry's tune is found now (SPEC-173); its own path if nowhere.
    std::string path_now(const Entry& entry) const;

    Files* files_;
    std::string folder_;
    const EntryResolver* resolver_;
    std::vector<Stored> stored_;
};

}  // namespace spz
