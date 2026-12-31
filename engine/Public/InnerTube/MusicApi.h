#pragma once
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/Lyrics/Lyrics.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    class InnerTubeClient;

    /** @brief One playlist edit (2.4.3). */
    struct PlaylistEdit {
        enum class Kind : std::uint8_t { AddVideo, RemoveVideo, MoveBefore, Rename, SetPrivacy };
        Kind Action = Kind::AddVideo;
        std::string VideoId{};      ///< Add / Remove (removedVideoId)
        std::string SetVideoId{};   ///< Remove / Move: the entry being removed or moved
        std::string BeforeSetVideoId{}; ///< Move: the entry to place it before (empty = end)
        std::string Value{};        ///< Rename: title. SetPrivacy: PUBLIC / UNLISTED / PRIVATE
    };

    /**
     * @brief Typed facade over InnerTube: the single entry point the rest of the engine
     *        (library sync, queue, UI bridges, MCP tools) uses to read and write YTM.
     *
     * Every call goes through InnerTubeClient, so it's rate-limited, authenticated and
     * error-mapped. Responses go through the fixture-tested Pages parsers.
     *
     * @note Blocking. Call from TaskPool workers.
     * @see docs/engine/INNERTUBE.md
     */
    class MusicApi {
    public:
        explicit MusicApi(InnerTubeClient& InClient);

        // --- Read (2.3) ---
        /** @brief Any shelf page by browse id (Pages::BrowseIds), optionally with chip/mood params. */
        Result<ShelfPage> GetShelfPage(const std::string& BrowseId, const std::string& Params = {}, const std::stop_token& Token = {});
        /**
         * @brief The charts page for a country (the picker's options come back in ShelfPage::Countries).
         * @param CountryCode Two upper-case letters ("ZZ" = global); anything else is InvalidArgument.
         */
        Result<ShelfPage> GetCharts(const std::string& CountryCode, const std::stop_token& Token = {});
        /** @brief Next batch of a shelf page or shelf. */
        Result<ShelfPage> GetContinuation(const std::string& ContinuationToken, const std::stop_token& Token = {});
        /**
         * @brief A playlist with tracks, following continuations up to MaxTracks.
         * @param PlaylistId With or without the "VL" prefix ("LM" = liked songs).
         */
        Result<Playlist> GetPlaylist(const std::string& PlaylistId, int MaxTracks = 5000, const std::stop_token& Token = {});
        /**
         * @brief Header plus the first batch of tracks (about 100), with the token for the rest.
         * @param PlaylistId With or without the "VL" prefix ("LM" = liked songs).
         */
        Result<Playlist> GetPlaylistFirstPage(const std::string& PlaylistId, const std::stop_token& Token = {});
        /**
         * @brief The next batch of a playlist's tracks: only Tracks and ContinuationToken are set
         *        (empty token = that was the last batch). One request.
         */
        Result<Playlist> GetPlaylistContinuation(const std::string& ContinuationToken, const std::stop_token& Token = {});
        Result<Album> GetAlbum(const std::string& BrowseId, const std::stop_token& Token = {});
        Result<Artist> GetArtist(const std::string& ChannelId, const std::stop_token& Token = {});
        /**
         * @brief Search. Pass a chip's params (from a previous result's Page.Chips) to filter
         *        (Songs, Videos, Albums, ...). Params come from YTM itself, never hardcoded.
         */
        Result<Pages::SearchResults> Search(const std::string& Query, const std::string& ChipParams = {}, const std::stop_token& Token = {});
        Result<std::vector<std::string>> GetSearchSuggestions(const std::string& Partial, const std::stop_token& Token = {});
        /** @brief Up-next for a track, optionally in a playlist/radio context. An empty VideoId starts at the playlist's first item. */
        Result<Pages::WatchNext> GetWatchNext(const std::string& VideoId, const std::string& PlaylistId = {}, const std::stop_token& Token = {});
        /** @brief Plain lyrics by lyrics browse id (from GetWatchNext). Empty optional = no lyrics. */
        Result<std::optional<Pages::PlainLyrics>> GetLyrics(const std::string& LyricsBrowseId, const std::stop_token& Token = {});
        /**
         * @brief Line-timed lyrics by lyrics browse id (8.1.1, ADR-0041): the same browse asked as
         *        the ANDROID_MUSIC client, without account cookies. Rate-limited like every call.
         * @param TrackDurationMs For the last line's end; 0 if unknown.
         * @return Empty optional = the track has no timed lyrics.
         */
        Result<std::optional<Lyrics::Document>> GetTimedLyrics(const std::string& LyricsBrowseId, std::int64_t TrackDurationMs, const std::stop_token& Token = {});
        /** @brief Track metadata for video ids (music/get_queue). */
        Result<std::vector<Track>> GetQueueTracks(const std::vector<std::string>& VideoIds, const std::stop_token& Token = {});

        // --- Mutations (2.4) ---
        /** @brief Like, dislike or clear the rating of a track (2.4.1). Indifferent = remove-like. */
        Result<void> RateTrack(const std::string& VideoId, LikeStatus Rating, const std::stop_token& Token = {});
        /**
         * @brief Rates a playlist. For an album's audio playlist (Album::AudioPlaylistId,
         *        "OLAK5uy_…") Like saves the album to the library and Indifferent removes it (2.4.4):
         *        the same likeEndpoint the album header's "Save to library" toggle carries.
         * @param PlaylistId Without the "VL" prefix (a "VL" prefix is stripped).
         */
        Result<void> RatePlaylist(const std::string& PlaylistId, LikeStatus Rating, const std::stop_token& Token = {});
        /** @return The new playlist id. */
        Result<std::string> CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy,
                                           const std::vector<std::string>& VideoIds = {}, const std::stop_token& Token = {});
        Result<void> DeletePlaylist(const std::string& PlaylistId, const std::stop_token& Token = {});
        Result<void> EditPlaylist(const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, const std::stop_token& Token = {});
        /** @brief Library add/remove and history removal (feedback tokens from parsed items). */
        Result<void> SendFeedback(const std::vector<std::string>& FeedbackTokens, const std::stop_token& Token = {});
        /**
         * @brief Subscribes to or unsubscribes from an artist's channel (2.4.5).
         * @param ChannelId Artist::ChannelId (the subscribe button's channel, which can differ from the page id).
         * @param Params Artist::SubscribeParams, sent with a subscribe as the web client does; may be empty.
         */
        Result<void> SetSubscribed(const std::string& ChannelId, bool bSubscribe, const std::stop_token& Token = {}, const std::string& Params = {});

    private:
        /** Shared InnerTube client. */
        InnerTubeClient& Client;
    };
} // namespace unsignedhx
