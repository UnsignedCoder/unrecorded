#pragma once
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief The YouTube Music side of the migration and the sync: every read and write the
     *        feature makes against the user's account (ADR-0191).
     *
     * Production: the Engine's implementation (Engine.cpp) searches through MusicApi (InnerTube
     * client, global RateLimiter) and writes through the Engine's own mutation commands, so every
     * like and playlist edit updates the synced library at once (LibraryEdits) and is followed by
     * the usual targeted refresh. The migration paces every network call through its own slow
     * bucket on top (MigrationService). Tests use a fake: no test touches a real account.
     *
     * Reads from the synced library (LikedSongs, OwnedPlaylists) cost no request; they are what
     * makes a re-run never duplicate.
     *
     * @note Blocking. Called from the migration worker only.
     */
    class IYtmTarget {
    public:
        virtual ~IYtmTarget() = default;

        // --- Reads ---
        /** @brief Song search (the "Songs" filter when YouTube Music offers it). One or two requests. */
        virtual Result<std::vector<Track>> SearchSongs(const std::string& Query, const std::stop_token& Token) = 0;
        /** @brief Album search (cards of kind Album or Single). */
        virtual Result<std::vector<Card>> SearchAlbums(const std::string& Query, const std::stop_token& Token) = 0;
        /** @brief Artist search (cards of kind Artist). */
        virtual Result<std::vector<Card>> SearchArtists(const std::string& Query, const std::stop_token& Token) = 0;
        virtual Result<Album> GetAlbum(const std::string& BrowseId, const std::stop_token& Token) = 0;
        virtual Result<Artist> GetArtist(const std::string& ChannelId, const std::stop_token& Token) = 0;
        /** @brief A playlist with all its tracks, fresh from YouTube Music. */
        virtual Result<Playlist> GetPlaylist(const std::string& PlaylistId, const std::stop_token& Token) = 0;
        /** @brief Liked songs from the synced library (no request). */
        virtual std::vector<Track> LikedSongs() = 0;
        /** @brief The user's own playlists from the synced library, with their tracks (no request). */
        virtual std::vector<Playlist> OwnedPlaylists() = 0;
        /** @brief A YouTube Music session is loaded. */
        virtual bool IsSignedIn() = 0;
        /** @brief Asks the library to sync (coalesced; the sync reads YouTube Music's side from the library). */
        virtual Result<void> RefreshLibrary(const std::stop_token& Token) = 0;
        /**
         * @brief Which account writes go to (the storage key of the active identity). The job and
         *        the sync remember it and stop if the user switched accounts since.
         */
        virtual std::string AccountKey() = 0;

        // --- Writes ---
        virtual Result<void> SetLiked(const std::string& VideoId, bool bLiked, const std::stop_token& Token) = 0;
        /** @return The new playlist id. */
        virtual Result<std::string> CreatePlaylist(const std::string& Title, const std::string& Description, const std::vector<std::string>& VideoIds,
                                                   const std::stop_token& Token) = 0;
        virtual Result<void> AddToPlaylist(const std::string& PlaylistId, const std::vector<std::string>& VideoIds, const std::stop_token& Token) = 0;
        /** @param Entries Rows of that playlist (VideoId and SetVideoId set). */
        virtual Result<void> RemoveFromPlaylist(const std::string& PlaylistId, const std::vector<Track>& Entries, const std::stop_token& Token) = 0;
        /** @brief Saves an album to the library by its audio playlist ("OLAK5uy_..."). */
        virtual Result<void> SaveAlbum(const std::string& AudioPlaylistId, const std::string& AlbumBrowseId, const std::stop_token& Token) = 0;
        virtual Result<void> Subscribe(const std::string& ChannelId, const std::string& Params, const std::stop_token& Token) = 0;
    };
} // namespace unsignedhx
