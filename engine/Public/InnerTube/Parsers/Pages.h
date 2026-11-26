#pragma once
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx::Pages {
    /**
     * @brief Page-level parsers for InnerTube responses. Pure functions over JSON, fixture-tested.
     *
     * Each returns ParseError only when the page's core structure is missing (real drift).
     * Optional parts degrade to empty fields.
     *
     * @see Renderers (shared building blocks), docs/engine/INNERTUBE.md (endpoint map)
     */

    /** Browse ids for the fixed YTM surfaces (Phase 2.3). */
    namespace BrowseIds {
        inline constexpr const char* Home = "FEmusic_home";
        inline constexpr const char* Explore = "FEmusic_explore";
        inline constexpr const char* NewReleases = "FEmusic_new_releases";
        inline constexpr const char* Charts = "FEmusic_charts";
        inline constexpr const char* MoodsAndGenres = "FEmusic_moods_and_genres";
        inline constexpr const char* LibraryPlaylists = "FEmusic_liked_playlists";
        inline constexpr const char* LibrarySongs = "FEmusic_liked_videos";
        inline constexpr const char* LibraryAlbums = "FEmusic_liked_albums";
        inline constexpr const char* LibraryArtists = "FEmusic_library_corpus_track_artists";
        inline constexpr const char* LibrarySubscriptions = "FEmusic_library_corpus_artists";
        inline constexpr const char* History = "FEmusic_history";
        inline constexpr const char* LikedSongs = "VLLM";
    } // namespace BrowseIds

    /** @brief Any shelf-based browse page (home, explore, charts, moods, library tabs, history). */
    Result<ShelfPage> ParseShelfPage(const nlohmann::json& Response);

    /**
     * @brief A continuation response for a shelf page or a single shelf.
     * Handles `continuationContents.{sectionListContinuation,musicShelfContinuation,musicPlaylistShelfContinuation,gridContinuation}`
     * and `onResponseReceivedActions[].appendContinuationItemsAction`.
     */
    Result<ShelfPage> ParseContinuation(const nlohmann::json& Response);

    /** @brief A playlist page (VL…), including owned-playlist detection and the track continuation. */
    Result<Playlist> ParsePlaylist(const nlohmann::json& Response, const std::string& PlaylistId);

    /** @brief An album page (MPREb_…). Album tracks inherit album name/art/artists from the header. */
    Result<Album> ParseAlbum(const nlohmann::json& Response, const std::string& BrowseId);

    /** @brief An artist page (UC…). */
    Result<Artist> ParseArtist(const nlohmann::json& Response, const std::string& ChannelId);

    /** @brief Search results: the top result (as a Card) plus category shelves; chips for filters. */
    struct SearchResults {
        std::optional<Card> TopResult;
        ShelfPage Page;
    };
    Result<SearchResults> ParseSearch(const nlohmann::json& Response);

    /** @brief `music/get_search_suggestions` → suggestion strings (history entries first). */
    std::vector<std::string> ParseSearchSuggestions(const nlohmann::json& Response);

    /** @brief `next` → up-next queue items plus the lyrics/related browse ids. */
    struct WatchNext {
        std::vector<Track> Queue;
        std::string PlaylistId;           ///< Queue context (radio / playlist)
        std::string LyricsBrowseId;       ///< "MPLYt…", empty if the track has no lyrics
        std::string RelatedBrowseId;      ///< "MPTRt…"
        std::string ContinuationToken;
        /** ATV↔OMV counterpart pairs (song id, video id) for canonicalisation (AI_AND_MCP M10). */
        std::vector<std::pair<std::string, std::string>> Counterparts;
        /** The requested track's rating for this account (player overlay); empty if the response has none (2.4.1). */
        std::optional<LikeStatus> CurrentLike;
    };
    Result<WatchNext> ParseWatchNext(const nlohmann::json& Response);

    /** @brief Plain (unsynced) lyrics from a lyrics browse page. */
    struct PlainLyrics {
        std::string Text;
        std::string Source;               ///< e.g. "Source: LyricFind"
    };
    std::optional<PlainLyrics> ParseLyrics(const nlohmann::json& Response);

    /** @brief `music/get_queue` → tracks for the given video ids. */
    std::vector<Track> ParseQueue(const nlohmann::json& Response);

    /** @brief A `playlistPanelVideoRenderer` (watch queue row) → Track. Public for reuse/tests. */
    std::optional<Track> ParsePanelVideo(const nlohmann::json& Renderer);
} // namespace unsignedhx::Pages
