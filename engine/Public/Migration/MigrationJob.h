#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Migration/MatchCache.h"
#include "engine/Public/Migration/MigrationTypes.h"

namespace unsignedhx {
    /** @brief Where a migration job stands. */
    enum class MigrationPhase : std::uint8_t {
        /** No job. */
        Idle,
        /** Searching YouTube Music for every selected song (cached verdicts are reused). */
        Matching,
        /** Liking, filling playlists, saving albums, subscribing. */
        Writing,
        /** Everything confident is written; uncertain or missing songs wait for the user. */
        Review,
        /** Finished. */
        Done,
        /** The user cancelled (what was written stays written). */
        Cancelled,
        /** Stopped by an error that needs the user (signed out, account switched). */
        Failed,
    };

    /** @brief What the user chose to migrate. */
    struct MigrationSelection {
        /** Spotify Liked Songs -> YouTube Music likes. */
        bool bLikedSongs = true;
        /** Playlists -> new YouTube Music playlists. */
        bool bPlaylists = true;
        /** Which playlists, by index in SourceLibrary::Playlists (empty with bPlaylists = all readable ones). */
        std::vector<int> PlaylistIndexes;
        /** Saved albums -> albums in the library. */
        bool bAlbums = false;
        /** Followed artists -> subscriptions. */
        bool bArtists = false;
    };

    /** @brief One playlist being migrated. */
    struct JobPlaylist {
        /** Name (untrusted; becomes the YouTube Music title). */
        std::string Name;
        /** Description (untrusted; a marker line is appended on YouTube Music). */
        std::string Description;
        /** Source songs in order (keys into MigrationJob::Tracks). */
        std::vector<std::string> TrackKeys;
        /** The YouTube Music playlist this fills (set once created; a re-run appends to it). */
        std::string YtmPlaylistId;
        /** Songs already in it (written or found there). */
        std::set<std::string> WrittenKeys;
        /** Spotify playlist id (empty from the export): lets the sync offer it as a pair. */
        std::string SpotifyId;
    };

    /** @brief State of a non-song item (album or artist). */
    enum class JobItemState : std::uint8_t { Pending, Done, AlreadyThere, NotFound, Failed };

    /** @brief One album or artist being migrated. */
    struct JobEntity {
        /** Album title or artist name. */
        std::string Name;
        /** Album artists (empty for an artist). */
        std::vector<std::string> Artists;
        /** State. */
        JobItemState State = JobItemState::Pending;
    };

    /** @brief Counters for the progress view. */
    struct MigrationCounts {
        /** Distinct songs selected. */
        int Songs = 0;
        /** Verdicts so far. */
        int Matched = 0;
        int Uncertain = 0;
        int NotFound = 0;
        int Skipped = 0;
        /** Songs with no verdict yet. */
        int Pending = 0;
        /** Writes done (likes + playlist entries) and the total to do. */
        int Written = 0;
        int ToWrite = 0;
        /** Albums and artists done (incl. already there) / total. */
        int AlbumsDone = 0;
        int AlbumsTotal = 0;
        int ArtistsDone = 0;
        int ArtistsTotal = 0;
        /** Playlists finished / total. */
        int PlaylistsDone = 0;
        int PlaylistsTotal = 0;
    };

    /** @brief The next unit of work (MigrationJob::Next). */
    struct MigrationStep {
        enum class Kind : std::uint8_t { None, MatchSong, LikeSong, FillPlaylist, SaveAlbum, FollowArtist, EnterReview, Finish };
        /** What to do. */
        Kind What = Kind::None;
        /** Song key (MatchSong, LikeSong). */
        std::string Key;
        /** Playlist, album or artist index. */
        std::size_t Index = 0;
    };

    /**
     * @brief A resumable migration (ADR-0194): what was selected, how far it got, and what was
     *        written where. Persisted as `migration/job.json` after every few steps, so it survives
     *        a crash or restart (it comes back paused).
     *
     * Next() is a pure function of the job and the match cache, so the state machine is tested
     * without a network:
     *
     * Matching (every song without a verdict) -> Writing (likes, then playlists in batches of 50,
     * then albums, then artists; only Matched or user-picked songs) -> Review (some songs are
     * Uncertain or NotFound and not skipped) or Done. Resolving review items and applying them
     * goes back to Writing. Pause/resume/cancel are flags the runner checks between steps.
     *
     * A song in Liked Songs and three playlists is one entry (searched once). Writes are recorded
     * per destination, so nothing is liked or added twice even across re-runs.
     *
     * @note Not thread-safe: owned by the migration worker; snapshots are copied out under the
     *       service's mutex.
     */
    class MigrationJob {
    public:
        /**
         * @brief A new job from a loaded source and the user's selection.
         * @param AccountKey The YouTube Music identity this job writes to.
         */
        static MigrationJob Create(const SourceLibrary& Source, const MigrationSelection& Selection, const std::string& AccountKey, std::int64_t NowUnix);

        nlohmann::json ToJson() const;
        /** @brief Validates and reads a job file; ParseError for anything it can't trust. */
        static Result<MigrationJob> FromJson(const nlohmann::json& Json);

        /** @brief The next unit of work given the verdicts known so far (pure). */
        MigrationStep Next(const MatchCache& Matches) const;
        /** @brief Counters (pure). */
        MigrationCounts Count(const MatchCache& Matches) const;
        /** @brief The video id to write for a song: a Matched or user-picked verdict, else empty. */
        static std::string WritableVideoId(const MatchCache& Matches, const std::string& Key);

        // --- State (public: the runner and the tests read and set it) ---
        /** Phase. */
        MigrationPhase Phase = MigrationPhase::Idle;
        /** The user paused it (or it came back from disk). */
        bool bPaused = false;
        /** YouTube Music identity the job writes to. */
        std::string AccountKey;
        /** When it was created. */
        std::int64_t CreatedAtUnix = 0;
        /** The last problem, for the UI (plain text, ours). */
        std::string LastError;
        /** Every distinct song, by key. */
        std::map<std::string, SourceTrack> Tracks;
        /** Liked songs in order (keys). */
        std::vector<std::string> LikedKeys;
        /** Liked songs already liked on YouTube Music (by us or found liked). */
        std::set<std::string> LikedWritten;
        /** Playlists. */
        std::vector<JobPlaylist> Playlists;
        /** Albums and artists. */
        std::vector<JobEntity> Albums;
        std::vector<JobEntity> Artists;
        /** Songs whose write failed for good (unavailable video, refused): not retried in this run. */
        std::set<std::string> FailedKeys;
    };

    /** @brief "idle", "matching", "writing", "review", "done", "cancelled", "failed". */
    const char* MigrationPhaseName(MigrationPhase Phase);
} // namespace unsignedhx
