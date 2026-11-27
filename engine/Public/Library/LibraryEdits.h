#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief Applies a mutation to a library snapshot locally, the way the server will (ADR-0171).
     *
     * The engine runs these on a copy (LibraryCacheManager::Update) right before it sends the
     * mutation, so the library page, the sidebar counts and the add-to-playlist menu change at
     * once. If the request fails, Restore() puts the affected part back from the snapshot taken
     * before the edit. If it succeeds, a debounced targeted refresh (LibrarySyncScheduler) asks
     * the server for that part, and the local copy follows whatever the server says.
     *
     * Only edits whose result is known for sure are applied: a track whose metadata isn't known
     * locally is not invented (the refresh brings it), and a saved album or a new subscription
     * waits for the refresh because the card isn't known.
     *
     * @note Pure functions over a snapshot: no I/O, no locking (the caller holds the snapshot copy).
     */
    class LibraryEdits {
    public:
        /** Track metadata by video id (the library, then the play queue), or nullopt. */
        using TrackLookup = std::function<std::optional<Track>(const std::string& VideoId)>;

        LibraryEdits() = delete;

        /** @brief The first copy of VideoId in any playlist of the snapshot (for TrackLookup). */
        static std::optional<Track> FindTrack(const LibrarySnapshot& Library, const std::string& VideoId);

        /**
         * @brief Adds, removes, moves, renames or re-privacies in the local copy of a playlist.
         * @param PlaylistId With or without "VL".
         * @param Lookup Metadata for added tracks; an unknown track is left to the refresh.
         * @return True if the snapshot changed.
         */
        static bool ApplyPlaylistEdits(LibrarySnapshot& Library, const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, const TrackLookup& Lookup);

        /**
         * @brief Adds a playlist the user just created (owned, right after liked songs).
         * @param VideoIds What it was created with; tracks not in Lookup are left to the refresh.
         */
        static bool AddCreatedPlaylist(LibrarySnapshot& Library, const std::string& PlaylistId, const std::string& Title, const std::string& Description,
                                       const std::string& Privacy, const std::vector<std::string>& VideoIds, const TrackLookup& Lookup);

        /** @brief Drops a playlist from the library (deleted). */
        static bool RemovePlaylist(LibrarySnapshot& Library, const std::string& PlaylistId);

        /**
         * @brief A track's rating: Like puts it at the top of liked songs (when its metadata is
         *        known), anything else takes it out; every library copy of it carries the new rating.
         */
        static bool ApplyTrackRating(LibrarySnapshot& Library, const std::string& VideoId, LikeStatus Rating, const TrackLookup& Lookup);

        /**
         * @brief A playlist's rating. For an album's audio playlist ("OLAK5uy_…") removing it takes
         *        the album out of the saved albums (matched by AlbumBrowseId or the card's playlist
         *        id); for any other playlist it takes a saved (not owned) playlist out of the library.
         *        Saving adds nothing locally (the card isn't known): the refresh brings it.
         */
        static bool ApplyPlaylistRating(LibrarySnapshot& Library, const std::string& PlaylistId, LikeStatus Rating, const std::string& AlbumBrowseId);

        /** @brief Unsubscribing removes the artist from Subscriptions; subscribing waits for the refresh. */
        static bool ApplySubscription(LibrarySnapshot& Library, const std::string& ChannelId, bool bSubscribe);

        /** @brief Puts Target's part of Now back as it was in Before (a mutation the server refused). */
        static bool Restore(LibrarySnapshot& Now, const LibrarySnapshot& Before, const LibraryTarget& Target);

        /** @brief True for an album's audio playlist id ("OLAK5uy_…", with or without "VL"). */
        static bool IsAlbumPlaylist(const std::string& PlaylistId);
    };
} // namespace unsignedhx
