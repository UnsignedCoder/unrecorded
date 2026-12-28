#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/Mcp/AiActivityLog.h"
#include "engine/Public/Mcp/ConsentGate.h"
#include "engine/Public/Mcp/McpServer.h"
#include "engine/Public/Mcp/ToolRegistry.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    class StatsService;

    /** @brief One queue entry as the tools see it. */
    struct ToolQueueItem {
        /** Unique per insertion (undo removes by it). */
        std::uint64_t ItemId = 0;
        /** The track (app metadata). */
        Track Song;
        /** "context", "user", "radio", "ai:<client>", "jam:<user>". */
        std::string Source;
    };

    /** @brief The queue at one revision. */
    struct ToolQueueState {
        /** Every item. */
        std::vector<ToolQueueItem> Items;
        /** Index of the current item (0 when empty). */
        std::size_t CurrentIndex = 0;
        /** QueueModel revision (optimistic concurrency for writes). */
        std::uint64_t Revision = 0;
    };

    /** @brief What's playing. */
    struct ToolNowPlaying {
        /** False when nothing is loaded. */
        bool bHasTrack = false;
        /** The track. */
        Track Song;
        /** "playing", "paused", "loading", "stopped". */
        std::string State = "stopped";
        /** Position. */
        std::int64_t PositionMs = 0;
        /** Duration (0 when unknown). */
        std::int64_t DurationMs = 0;
    };

    /** @brief Library counts (names only if the user opted in, m2). */
    struct ToolLibraryCounts {
        /** Playlists in the library. */
        int Playlists = 0;
        /** Liked songs. */
        int LikedSongs = 0;
        /** Saved albums. */
        int Albums = 0;
        /** Library artists. */
        int Artists = 0;
        /** Subscriptions. */
        int Subscriptions = 0;
        /** Playlist names; the toolset only returns them when "share playlist names" is on. */
        std::vector<std::string> PlaylistNames;
        /** False when no library snapshot exists yet (signed out, never synced). */
        bool bAvailable = false;
    };

    /** @brief An artist from InnerTube (untrusted name). */
    struct ToolArtist {
        /** Channel id. */
        std::string ChannelId;
        /** Name. */
        std::string Name;
    };

    /** @brief playback_control actions. */
    enum class ToolPlaybackAction : std::uint8_t { Play, Pause, Next, Previous };

    /**
     * @brief What the tools need from the app. Implemented over the Engine (EngineToolHost) and by a
     *        fake in tests. Every method that reaches InnerTube takes the call's stop token and goes
     *        through the account RateLimiter; the toolset adds the AI buckets in front.
     *
     * @note Called on TaskPool workers. Implementations must be thread-safe and may block.
     */
    class IMusicToolHost {
    public:
        virtual ~IMusicToolHost() = default;
        /** @brief Queue snapshot. */
        virtual ToolQueueState GetQueue() const = 0;
        /** @brief Playback snapshot. */
        virtual ToolNowPlaying GetNowPlaying() const = 0;
        /** @brief Library counts. */
        virtual ToolLibraryCounts GetLibraryCounts() const = 0;
        /** @brief Recent plays from listening.db (incognito plays are never there). */
        virtual std::vector<PlayRecord> GetRecentPlays(int Limit) const = 0;
        /** @brief Catalog search: songs and artists from one InnerTube search. */
        virtual Result<std::pair<std::vector<Track>, std::vector<ToolArtist>>> Search(const std::string& Query, std::stop_token Cancel) = 0;
        /** @brief An artist's "fans also like" artists. */
        virtual Result<std::vector<ToolArtist>> GetRelatedArtists(const std::string& ChannelId, std::stop_token Cancel) = 0;
        /** @brief An artist's top songs. */
        virtual Result<std::vector<Track>> GetArtistTopSongs(const std::string& ChannelId, std::stop_token Cancel) = 0;
        /**
         * @brief Canonical metadata for video ids, confirmed playable. Ids InnerTube doesn't return
         *        as available tracks are left out (the toolset rejects the call then).
         */
        virtual Result<std::vector<Track>> ResolveTracks(const std::vector<std::string>& VideoIds, std::stop_token Cancel) = 0;
        /** @brief QueueModel::InsertUpcoming. */
        virtual Result<std::vector<std::uint64_t>> InsertUpcoming(const std::vector<Track>& Tracks, std::size_t Offset, const std::string& Source,
                                                                  std::uint64_t ExpectedRevision) = 0;
        /** @brief QueueModel::ReplaceUpcoming. */
        virtual Result<void> ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, std::uint64_t ExpectedRevision) = 0;
        /** @brief QueueModel::RemoveItems. */
        virtual std::size_t RemoveItems(const std::vector<std::uint64_t>& ItemIds) = 0;
        /** @brief Serialised queue (QueueModel::ToJson) for an undo snapshot. */
        virtual nlohmann::json SnapshotQueue() const = 0;
        /** @brief Restores a snapshot (QueueModel::FromJson). */
        virtual Result<void> RestoreQueue(const nlohmann::json& Snapshot) = 0;
        /** @brief Play/pause/next/previous. */
        virtual Result<void> Playback(ToolPlaybackAction Action) = 0;
    };

    /** @brief Toolset switches the user controls (Settings > AI). */
    struct MusicToolsetOptions {
        /** Return playlist names from get_library_overview (m2). Off by default. */
        bool bSharePlaylistNames = false;
        /** Leave AI-queued plays out of stats (and Liner Notes). */
        bool bExcludeAiPlaysFromStats = false;
        /** AI InnerTube bucket: burst. All AI clients share it, under the global RateLimiter. */
        double AiBurst = 4;
        /** AI InnerTube bucket: sustained requests per second (0.2 = 12 a minute). */
        double AiPerSecond = 0.2;
        /** search_catalog calls per turn (per minute for external clients). */
        int SearchesPerTurn = 3;
        /** search_catalog calls per minute per client. */
        int SearchesPerMinute = 6;
    };

    /**
     * @brief The MVP tools, prompts and resources (docs/ai/AI_AND_MCP.md "Tools (MVP)", plan 13.4).
     *
     * Reads: get_listening_summary, get_top_artists, get_top_tracks, get_recent_plays,
     * get_library_overview, search_catalog, get_related_artists, get_artist_top_songs,
     * get_now_playing, get_queue. Writes: queue_add, queue_replace, playback_control.
     * No account writes (no create_playlist, like_track: B2).
     *
     * - Inputs: valijson against the published schema (ToolRegistry); ids by pattern; before any
     *   write, every id is resolved through InnerTube and must come back as an available track.
     * - Outputs: third-party strings only in structured fields, sanitised and capped; descriptions
     *   say values are untrusted; results stay under 8 KB.
     * - Writes: revision check, app-computed WriteProposal, ConsentGate, then apply with the
     *   revision checked again atomically (the user may have edited the queue while the dialog was
     *   open), activity entry with one-step undo.
     * - InnerTube from AI tools: a dedicated token bucket (shared by every AI caller) in front of
     *   the account RateLimiter, plus per-turn and per-minute search caps per client. A bucket that
     *   is empty fails the call (no waiting, no bursts).
     *
     * @note Thread-safe; handlers run on TaskPool workers.
     */
    class MusicToolset {
    public:
        /**
         * @brief Builds the toolset.
         * @param InHost App access (outlives the toolset).
         * @param InStats Listening stats; may be null (history unavailable: stats tools return isError).
         * @param InGate Consent (outlives the toolset).
         * @param InLog Activity log (outlives the toolset).
         * @param InOptions Switches.
         */
        MusicToolset(IMusicToolHost& InHost, StatsService* InStats, ConsentGate& InGate, AiActivityLog& InLog, MusicToolsetOptions InOptions = {});

        /** @brief Registers every tool. */
        Result<void> RegisterAll(ToolRegistry& Registry);
        /** @brief The prompts (liner_notes, discover_artists, discover_songs, build_queue). */
        std::vector<McpPrompt> Prompts() const;
        /** @brief The resources (unrecorded://stats/{period}, unrecorded://liner-notes/{year}). */
        McpResourceProvider Resources();

        /**
         * @brief One-step undo of an AI write, from the toast or the activity panel.
         *
         * queue_add: the AI's items are removed, at any time. queue_replace: while the queue is
         * untouched the snapshot is restored exactly; once playback has only moved on (the next
         * song started, nothing edited) the replaced songs go back after the current song and
         * the AI's songs that haven't played yet are removed. After any edit of the queue the
         * replace can't be undone, and its activity entry stops offering Undo.
         *
         * The newest MaxUndoRecords writes keep an undo record; an older entry stops offering
         * Undo when its record is dropped, so the panel never shows a button that can't work.
         *
         * @param ActivityId The write's activity entry.
         * @return NotFound if nothing to undo; InvalidState if the queue was edited since a
         *         queue_replace (restoring would discard the user's edits).
         */
        Result<void> Undo(std::uint64_t ActivityId);

        /** @brief Updates the user's switches. */
        void SetOptions(const MusicToolsetOptions& InOptions);
        /** @brief Current switches. */
        MusicToolsetOptions GetOptions() const;
        /** @brief Sets the stats service (history became available, or went away). */
        void SetStats(StatsService* InStats);

        /** @brief The app-written notice every tool description carries. */
        static const char* UntrustedNotice();

    private:
        /** Undo records kept (the newest writes). */
        static constexpr std::size_t MaxUndoRecords = 20;

        /** What undo needs for one write. */
        struct UndoRecord {
            /** Item ids the write added (queue_add: removed by undo; queue_replace: the AI's songs). */
            std::vector<std::uint64_t> AddedItems;
            /** queue_replace only: the whole queue before it, for an exact restore. */
            std::optional<nlohmann::json> Snapshot;
            /** queue_replace only: the upcoming items it removed, re-inserted if playback moved on. */
            std::vector<ToolQueueItem> RemovedItems;
            /** queue_replace only: every item id right after it (unchanged = nothing was edited). */
            std::vector<std::uint64_t> ItemIdsAfter;
            /** Queue revision right after the write. */
            std::uint64_t RevisionAfter = 0;
        };

        /** Takes one token from the AI bucket; false = rate limited. */
        bool TryAiRequest();
        /** Search caps per client/turn and per minute; false = over the cap. */
        bool TrySearch(const ToolCallContext& Context);
        /** Records a tool call. */
        std::uint64_t Log(const ToolCallContext& Context, const std::string& Tool, const std::string& Outcome, const std::string& Detail, bool bUndoable = false);
        /** Stats JSON for a range (shared by tools and resources). */
        Result<nlohmann::json> SummaryJson(const std::string& Label, bool bIsYear, int Year);

        /** App access. */
        IMusicToolHost& Host;
        /** Consent. */
        ConsentGate& Gate;
        /** Activity. */
        AiActivityLog& Activity;
        /** Shared AI InnerTube bucket. */
        std::unique_ptr<RateLimiter> AiBucket;

        /** Guards the members below. */
        mutable std::mutex Mutex;
        /** Stats (not owned, may be null). */
        StatsService* Stats = nullptr;
        /** Switches. */
        MusicToolsetOptions Options;
        /** Searches per (client, turn). */
        std::map<std::pair<std::string, std::string>, int> TurnSearches;
        /** Search times per client (per-minute cap). */
        std::map<std::string, std::vector<std::chrono::steady_clock::time_point>> MinuteSearches;
        /** Undo records by activity id. */
        std::map<std::uint64_t, UndoRecord> Undos;
    };
} // namespace unsignedhx
