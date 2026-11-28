#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace unsignedhx {
    /**
     * @brief Canonical data model shared by the parsers, the cache (`metadata.json`) and both UIs.
     *
     * Field names follow the original design doc's track schema (snake_case in JSON),
     * extended with like status, availability and feedback tokens.
     * `resources/metadata_schema.json` is the validating mirror of these structs, so
     * change both together.
     *
     * @see docs/engine/LIBRARY_AND_SEARCH.md, docs/engine/INNERTUBE.md
     */

    /** @brief A reference to an artist (name always; id when YTM links it). */
    struct ArtistRef {
        std::string Id;   ///< Channel/browse id ("UC..."), may be empty for unlinked credits
        std::string Name; ///< Display name
    };

    /** @brief A reference to an album. */
    struct AlbumRef {
        std::string Id;   ///< Browse id ("MPREb_..."), may be empty
        std::string Name; ///< Display name
    };

    /** @brief The user's rating of a track. */
    enum class LikeStatus : std::uint8_t {
        Indifferent,
        Like,
        Dislike,
    };

    /** @brief A playable song or video. */
    struct Track {
        std::string VideoId;                 ///< 11-char video id
        std::string Title;
        std::vector<ArtistRef> Artists;
        AlbumRef Album;
        int DurationSeconds = 0;             ///< 0 when unknown
        std::string DurationLabel;           ///< "3:33" as shown by YTM
        bool bExplicit = false;
        std::string ThumbnailUrl;            ///< Largest thumbnail
        std::string SetVideoId;              ///< Playlist-entry id (needed to remove/move in a playlist)
        LikeStatus Like = LikeStatus::Indifferent;
        bool bIsAvailable = true;            ///< false = greyed out (region/removed)
        std::string FeedbackAddToken;        ///< Library add token (where offered)
        std::string FeedbackRemoveToken;     ///< Library remove token
        std::string FeedbackHistoryRemoveToken; ///< "Remove from history" token (history rows only, 2.4.6)
    };

    /** @brief What a card or item navigates to. */
    enum class ItemKind : std::uint8_t {
        Unknown,
        Song,
        Video,
        Album,
        Single,
        Playlist,
        Artist,
        Podcast,
        Episode,
        Mood,
    };

    /** @brief A card in a shelf/grid (album, playlist, artist, song tile...). */
    struct Card {
        ItemKind Kind = ItemKind::Unknown;
        std::string Title;
        std::string Subtitle;            ///< Joined subtitle runs ("Album • Artist • 2024")
        std::string BrowseId;            ///< Target of a browse navigation
        std::string BrowseParams;        ///< Opaque params for that browse (mood/genre pages); never shown
        std::string VideoId;             ///< Target of a watch navigation
        std::string PlaylistId;          ///< Watch playlist / shuffle context
        std::string ThumbnailUrl;
        std::vector<ArtistRef> Artists;  ///< Linked artists in the subtitle
        std::string Year;
        bool bExplicit = false;
    };

    /** @brief A titled row of content (carousel or list shelf). */
    struct Shelf {
        std::string Title;
        std::string Strapline;                 ///< Small text above the title, if any
        std::string MoreBrowseId;              ///< "More" link target
        std::string MoreBrowseParams;          ///< Params for that "More" browse (artist discography, live performances); never shown. API v3
        std::vector<Card> Cards;               ///< Carousel/grid items
        std::vector<Track> Tracks;             ///< List-style items (songs)
        std::string ContinuationToken;         ///< For loading more rows into this shelf
    };

    /** @brief A playlist header plus its tracks. */
    struct Playlist {
        std::string Id;                        ///< Without the "VL" prefix
        std::string Title;
        std::string Description;
        std::string Author;
        std::string Privacy;                   ///< PUBLIC / UNLISTED / PRIVATE (when known)
        int TrackCount = 0;
        std::string ThumbnailUrl;
        bool bOwned = false;                   ///< The user can edit it
        std::string AuthorId;                  ///< Owner's channel id when linked. API v3
        std::string Year;                      ///< "2026" from the header subtitle. API v3
        std::string DurationLabel;             ///< "3 hours, 15 minutes" as shown by YTM. API v3
        std::vector<Track> Tracks;
        std::string ContinuationToken;
    };

    /** @brief An album page. */
    struct Album {
        std::string BrowseId;
        std::string AudioPlaylistId;           ///< "OLAK5uy_..." playlist that plays the album
        std::string Title;
        std::string Type;                      ///< Album / Single / EP
        std::string Year;
        std::vector<ArtistRef> Artists;
        std::string ThumbnailUrl;
        std::string Description;
        int TrackCount = 0;
        std::string DurationLabel;
        bool bExplicit = false;
        std::vector<Track> Tracks;
        std::vector<Shelf> MoreShelves;        ///< Carousels under the tracks ("Releases for you", other versions). API v3
        bool bInLibrary = false;               ///< The header's "Save to library" toggle is on (2.4.4)
    };

    /** @brief An artist page. */
    struct Artist {
        std::string ChannelId;
        std::string Name;
        std::string Description;
        std::string ThumbnailUrl;
        std::string SubscriberCountText;
        std::string MonthlyListenersText;      ///< "635M monthly audience". API v3
        bool bSubscribed = false;
        std::string ShuffleId;                 ///< Watch playlist for "Shuffle"
        std::string RadioId;                   ///< Watch playlist for "Radio"
        std::vector<Shelf> Shelves;            ///< Top songs, albums, singles, videos, similar...
        std::string SubscribeParams;           ///< The subscribe button's endpoint params (sent with a subscribe, 2.4.5)
    };

    /** @brief A content page made of shelves (home, explore, search results...). */
    struct ShelfPage {
        std::string Title;
        std::vector<Shelf> Shelves;
        std::vector<std::pair<std::string, std::string>> Chips; ///< (label, params) filter chips
        std::string ContinuationToken;         ///< More shelves
        std::vector<std::pair<std::string, std::string>> Countries; ///< Charts: (name, ISO code) country picker options. API v3
        std::string Country;                   ///< Charts: the selected country code ("ZZ" = global). API v3
    };

    // --- JSON (canonical cache form) ---
    nlohmann::json ToJson(const ArtistRef& Value);
    nlohmann::json ToJson(const AlbumRef& Value);
    nlohmann::json ToJson(const Track& Value);
    nlohmann::json ToJson(const Card& Value);
    nlohmann::json ToJson(const Shelf& Value);
    nlohmann::json ToJson(const Playlist& Value);
    nlohmann::json ToJson(const Album& Value);
    nlohmann::json ToJson(const Artist& Value);
    nlohmann::json ToJson(const ShelfPage& Value);
    Track TrackFromJson(const nlohmann::json& Json);
    /** @brief Inverse of ToJson(Card); every field type-checked (a wrong type reads as empty). */
    Card CardFromJson(const nlohmann::json& Json);
    /** @brief Inverse of ToJson(Shelf); type-checked like TrackFromJson. */
    Shelf ShelfFromJson(const nlohmann::json& Json);
    /** @brief Inverse of ToJson(ShelfPage); type-checked like TrackFromJson (the page cache reads disk data with it). */
    ShelfPage ShelfPageFromJson(const nlohmann::json& Json);
    /** @brief Inverse of ToJson(Album); type-checked like TrackFromJson (the detail page cache reads disk data with it, API v19). */
    Album AlbumFromJson(const nlohmann::json& Json);
    /** @brief Inverse of ToJson(Artist); type-checked like TrackFromJson (API v19). */
    Artist ArtistFromJson(const nlohmann::json& Json);

    /** @brief Stable lower-case name ("song", "album", ...). */
    const char* ItemKindName(ItemKind Kind);
} // namespace unsignedhx
