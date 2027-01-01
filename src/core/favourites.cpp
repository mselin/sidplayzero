// SPDX-License-Identifier: GPL-3.0-or-later
// Favourites (SPEC-171): a playlist like any other, looked up by its name each time. Nothing of it is kept here, so the
// stars are right also after the user has changed it on the Playlist screen.
#include "spz/favourites.h"

#include <algorithm>

#include "spz/playlist.h"

namespace spz {

Favourites::Favourites(Playlists* playlists) : playlists_(playlists) {}

ListsResult Favourites::toggle(const Entry& entry) {
    const Playlist* favourites = playlists_->find(kFavouritesName);
    const std::size_t count = favourites == nullptr ? 0 : favourites->entries.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (favourites->entries[i].entry != entry) continue;
        ListsResult result = playlists_->remove_entry(kFavouritesName, i);
        if (result.ok) result.message = "MSG_FAV_REMOVED";
        return result;
    }
    ListsResult result = playlists_->add(kFavouritesName, entry);
    if (result.ok) {
        result.message = "MSG_FAV_ADDED";
        result.about.clear();
    }
    return result;
}

template <typename Test>
static bool any_entry(const Playlists& playlists, Test test) {
    const Playlist* favourites = playlists.find(kFavouritesName);
    return favourites != nullptr &&
           std::any_of(favourites->entries.begin(), favourites->entries.end(),
                       [&test](const PlaylistEntry& entry) { return test(entry.entry); });
}

bool Favourites::has_tune(const std::string& path) const {
    return any_entry(*playlists_, [&path](const Entry& entry) { return entry.path == path; });
}

bool Favourites::has_playing(const std::string& path, int playing_subtune, int default_subtune) const {
    return any_entry(*playlists_, [&](const Entry& entry) {
        const bool means_default = entry.subtune == 0 && playing_subtune == default_subtune;
        return entry.path == path && (means_default || entry.subtune == playing_subtune);
    });
}

}  // namespace spz
