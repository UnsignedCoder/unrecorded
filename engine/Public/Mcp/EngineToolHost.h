#pragma once
#include "engine/Public/Mcp/MusicTools.h"

namespace unsignedhx {
    class Engine;

    /**
     * @brief IMusicToolHost over the real Engine: QueueModel for queue reads and revision-checked
     *        writes, PlaybackController for playback, the library snapshot for counts, and
     *        `Engine::Music()` for InnerTube (search, artist pages, `get_queue` for id resolution)
     *        with the tool call's stop token, so a cancelled call aborts its request.
     *
     * All InnerTube calls go through MusicApi, which waits on the account RateLimiter; the
     * MusicToolset's AI bucket sits in front of that.
     *
     * @note Thread-safe; methods block (TaskPool only).
     */
    class EngineToolHost final : public IMusicToolHost {
    public:
        /** @param InEngine The engine (outlives this). */
        explicit EngineToolHost(Engine& InEngine) : Owner(InEngine) {}

        ToolQueueState GetQueue() const override;
        ToolNowPlaying GetNowPlaying() const override;
        ToolLibraryCounts GetLibraryCounts() const override;
        std::vector<PlayRecord> GetRecentPlays(int Limit) const override;
        Result<std::pair<std::vector<Track>, std::vector<ToolArtist>>> Search(const std::string& Query, std::stop_token Cancel) override;
        Result<std::vector<ToolArtist>> GetRelatedArtists(const std::string& ChannelId, std::stop_token Cancel) override;
        Result<std::vector<Track>> GetArtistTopSongs(const std::string& ChannelId, std::stop_token Cancel) override;
        Result<std::vector<Track>> ResolveTracks(const std::vector<std::string>& VideoIds, std::stop_token Cancel) override;
        Result<std::vector<std::uint64_t>> InsertUpcoming(const std::vector<Track>& Tracks, std::size_t Offset, const std::string& Source,
                                                          std::uint64_t ExpectedRevision) override;
        Result<void> ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, std::uint64_t ExpectedRevision) override;
        std::size_t RemoveItems(const std::vector<std::uint64_t>& ItemIds) override;
        nlohmann::json SnapshotQueue() const override;
        Result<void> RestoreQueue(const nlohmann::json& Snapshot) override;
        Result<void> Playback(ToolPlaybackAction Action) override;

    private:
        /** The engine. */
        Engine& Owner;
    };
} // namespace unsignedhx
