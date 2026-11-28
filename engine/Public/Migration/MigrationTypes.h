#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace unsignedhx {
    /**
     * @brief Plain data shared by the migration and two-way sync feature (ADR-0191 to ADR-0195).
     *
     * Everything here comes from another service (Spotify) or a file the user picked (the
     * Spotify data export), so every string is untrusted display text: the UI shows it as plain
     * text only, and nothing here is ever a path, a URL to open, or a command.
     *
     * @see docs/engine/MIGRATION.md
     */

    /** @brief A song on the source side (Spotify): what the matcher searches YouTube Music for. */
    struct SourceTrack {
        /** Spotify track id (22 base62 characters), empty for an export row without a URI or a local file. */
        std::string Id;
        /** Track title as Spotify shows it. */
        std::string Title;
        /** Credited artists, primary first. */
        std::vector<std::string> Artists;
        /** Album name (may be empty). */
        std::string Album;
        /** Length in ms, 0 when unknown (the data export has none). */
        int DurationMs = 0;
        /** Explicit flag (false when unknown). */
        bool bExplicit = false;
        /** ISRC from `external_ids` (API only; not used to search YouTube Music, which has none). */
        std::string Isrc;

        /**
         * @brief Stable key for the match cache and the job: `sp:<id>` when the id is known, else
         *        `x:` plus 16 hex digits of SHA-256 over the normalised title and first artist.
         */
        std::string Key() const;
        /** @brief "Artist A, Artist B". */
        std::string ArtistsText() const;
    };

    /** @brief A playlist on the source side. */
    struct SourcePlaylist {
        /** Spotify playlist id (empty for an export playlist). */
        std::string Id;
        /** Name (untrusted). */
        std::string Name;
        /** Description (untrusted). */
        std::string Description;
        /** The user owns (or collaborates on) it. Development-mode apps can read items of these only. */
        bool bOwned = true;
        /** Spotify's snapshot id (changes on every edit; the sync skips a re-read when it is unchanged). */
        std::string SnapshotId;
        /** Tracks, in order. */
        std::vector<SourceTrack> Tracks;
        /** Total items Spotify reports (can be more than Tracks when items were unreadable). */
        int TotalItems = 0;
        /** False when the API refused the items (a followed playlist in development mode). */
        bool bItemsReadable = true;
        /** False when the items were read only in part (cap, page limit, off-host `next`): the sync then removes nothing. */
        bool bItemsComplete = true;
    };

    /** @brief A saved album on the source side. */
    struct SourceAlbum {
        /** Spotify album id (may be empty for an export row). */
        std::string Id;
        /** Album title. */
        std::string Title;
        /** Album artists. */
        std::vector<std::string> Artists;
    };

    /** @brief A followed artist on the source side. */
    struct SourceArtist {
        /** Spotify artist id (may be empty). */
        std::string Id;
        /** Artist name. */
        std::string Name;
    };

    /** @brief Where a source library came from. */
    enum class SourceOrigin : std::uint8_t {
        /** Nothing loaded. */
        None,
        /** Read through the Spotify Web API (read and write, two-way sync possible). */
        SpotifyApi,
        /** Imported from Spotify's "Download your data" export (read only, no cap, no API). */
        SpotifyExport,
    };

    /** @brief Everything the user can migrate, read from one source. */
    struct SourceLibrary {
        /** API or export. */
        SourceOrigin Origin = SourceOrigin::None;
        /** Liked Songs, newest first. */
        std::vector<SourceTrack> Liked;
        /** Playlists (owned ones first, as the source lists them). */
        std::vector<SourcePlaylist> Playlists;
        /** Saved albums. */
        std::vector<SourceAlbum> Albums;
        /** Followed artists. */
        std::vector<SourceArtist> Artists;
        /** Rows skipped while reading (local files, podcasts, malformed rows). */
        int SkippedRows = 0;
    };

    /** @brief How sure the matcher is that a YouTube Music song is the source song. */
    enum class MatchConfidence : std::uint8_t {
        /** Not searched yet. */
        Pending,
        /** Confident: written without asking. */
        Matched,
        /** Plausible candidates, none clearly right: the user reviews it. */
        Uncertain,
        /** Nothing close enough. */
        NotFound,
    };

    /** @brief One YouTube Music song the matcher considered. */
    struct MatchCandidate {
        /** 11-character video id. */
        std::string VideoId;
        /** Title (untrusted, from YouTube Music). */
        std::string Title;
        /** "Artist A, Artist B". */
        std::string Artists;
        /** Album name. */
        std::string Album;
        /** Length in seconds (0 when unknown). */
        int DurationSeconds = 0;
        /** Explicit badge. */
        bool bExplicit = false;
        /** Matcher score, 0..1. */
        double Score = 0.0;
    };

    /** @brief The matcher's verdict for one source song (cached across runs). */
    struct MatchOutcome {
        /** Verdict. */
        MatchConfidence Confidence = MatchConfidence::Pending;
        /** The chosen video id (Matched, or Uncertain resolved by the user); empty otherwise. */
        std::string VideoId;
        /** Best score. */
        double Score = 0.0;
        /** The best few candidates (kept for the review list; at most 5). */
        std::vector<MatchCandidate> Candidates;
        /** The user picked VideoId in the review list (never overwritten by a re-run). */
        bool bUserChosen = false;
        /** The user chose to skip this song. */
        bool bSkipped = false;
    };

    // --- JSON (persisted files: the match cache, the job, the sync state) ---
    nlohmann::json ToJson(const SourceTrack& Value);
    /** @brief Inverse of ToJson; type-checked and size-bounded (a wrong type reads as empty). */
    SourceTrack SourceTrackFromJson(const nlohmann::json& Json);
    nlohmann::json ToJson(const MatchCandidate& Value);
    MatchCandidate MatchCandidateFromJson(const nlohmann::json& Json);
    nlohmann::json ToJson(const MatchOutcome& Value);
    MatchOutcome MatchOutcomeFromJson(const nlohmann::json& Json);
    /** @brief "pending", "matched", "uncertain", "not_found". */
    const char* MatchConfidenceName(MatchConfidence Value);
    /** @brief Inverse of MatchConfidenceName (unknown text reads as Pending). */
    MatchConfidence MatchConfidenceFromName(const std::string& Name);

    /** @brief True for an 11-character YouTube video id ([A-Za-z0-9_-]). */
    bool IsValidVideoId(const std::string& Id);
    /** @brief True for a 22-character Spotify base62 id. */
    bool IsValidSpotifyId(const std::string& Id);
    /** @brief Truncates untrusted text to MaxBytes on a UTF-8 boundary and drops control characters. */
    std::string CleanText(const std::string& Text, std::size_t MaxBytes = 300);
} // namespace unsignedhx
