#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Audio/Player.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Jam/DriftController.h"
#include "engine/Public/Jam/JamTypes.h"

namespace unsignedhx {
    /** @brief What the local player is doing, as the Jam sees it. */
    struct JamLocalState {
        /** Video loaded or loading (empty = nothing). */
        std::string VideoId;
        /** Player state. */
        PlayerState State = PlayerState::Idle;
        /** Position from the audio sample clock (native) or the last tick (fallback). */
        std::int64_t PositionMs = 0;
        /** A load is in progress. */
        bool bLoading = false;
        /** Rate control is possible (false on the WebView2 fallback: hard-seek-only, 10.6.7). */
        bool bRateControl = true;
        /** The rate in effect. */
        double Rate = 1.0;
        /** Code of the last load error (None if none). */
        ErrorCode LastErrorCode = ErrorCode::None;
        /** The video that error is about. */
        std::string LastErrorVideoId;
    };

    /**
     * @brief The local playback the Jam drives (the engine's PlaybackController, or a simulated
     *        player in tests and headless CLI participants).
     *
     * Every call must return quickly (queue the work): it is called from the Jam thread.
     */
    class IJamPlayer {
    public:
        virtual ~IJamPlayer() = default;
        /** @brief Current local state (cheap, lock-free or briefly locked). */
        virtual JamLocalState GetLocalState() const = 0;
        /**
         * @brief Replaces local playback with Track (Upcoming is the room's next items, so the
         *        next stream can be pre-resolved, 10.6.5). No local auto-advance and no skipping
         *        past an unplayable track: the room decides what plays.
         * @param StartMs Position to start at.
         * @param bStartPaused Load without starting output (a scheduled start follows).
         */
        virtual void Load(const JamTrack& Track, const std::vector<JamTrack>& Upcoming, std::int64_t StartMs, bool bStartPaused) = 0;
        /** @brief Starts or resumes output. */
        virtual void Play() = 0;
        /** @brief Pauses output. */
        virtual void Pause() = 0;
        /** @brief Seeks. */
        virtual void Seek(std::int64_t PositionMs) = 0;
        /** @brief Playback rate (1.0 normal; the Jam stays within ±2%). */
        virtual void SetRate(double Rate) = 0;
        /** @brief Stops (the room stopped). */
        virtual void Stop() = 0;
        /** @brief The Jam ended: rate back to 1.0 and normal local queue behaviour (auto-advance) restored. */
        virtual void Release() = 0;
    };

    /** @brief The host's latest pulse as a guest received it. */
    struct JamPlayheadSample {
        /** Item the pulse is about. */
        std::string ItemId;
        /** Host position at SampledAtServerMs. */
        std::int64_t PosMs = 0;
        /** Server time the host read its sample clock. */
        std::int64_t SampledAtServerMs = 0;
        /** Host was playing. */
        bool bPlaying = false;
        /** Local steady time it arrived. */
        double ReceivedLocalMs = 0.0;
    };

    /** @brief The follower's view, for the UI ("Resyncing", "Unavailable in your region", drift). */
    enum class JamSyncState : std::uint8_t {
        /** Nothing to follow (no room playback). */
        Idle,
        /** Loading the room's track. */
        Loading,
        /** Loaded, waiting for a scheduled start. */
        Waiting,
        /** Playing in sync (under the deadband) or paused with the room. */
        InSync,
        /** Rate-correcting. */
        Correcting,
        /** A hard seek is settling. */
        Seeking,
        /** The track can't play here: muted locally, still following (10.6.6). */
        Unavailable,
        /** Disconnected, playing on the local clock (up to 10 s, 10.6.4). */
        OpenLoop,
        /** Disconnected longer, or waiting for a resync snapshot: no corrections. */
        Resyncing,
    };

    /** @brief Inputs of one follower tick. */
    struct JamFollowInput {
        /** The room (null = not in a room). */
        const JamRoomState* Room = nullptr;
        /** Latest host pulse, if any. */
        std::optional<JamPlayheadSample> Playhead;
        /** Server time now (local steady + clock offset). */
        double ServerNowMs = 0.0;
        /** Local steady time now. */
        double LocalNowMs = 0.0;
        /** Clock offset (server - local), to convert scheduled times to local. */
        double OffsetMs = 0.0;
        /** We hold the host seat. */
        bool bIsHost = false;
        /** The socket is up and the room state is current. */
        bool bConnected = true;
        /** How long we've been disconnected (ms), when not connected. */
        double DisconnectedForMs = 0.0;
        /** A resync snapshot is pending (seq gap). */
        bool bAwaitingSnapshot = false;
        /** Scheduled-start lead from the server limits. */
        std::int64_t TransitionLeadMs = 750;
    };

    /** @brief Outputs of one tick. */
    struct JamFollowOutput {
        /** Ask to be ticked again at this local time (a scheduled start), if sooner than the regular tick. */
        std::optional<double> WakeAtLocalMs;
        /** Host only: send `playback skip` with this from_item_id (auto-advance). */
        std::optional<std::string> SkipFromItemId;
        /** Host only: send `playback play` (room idle with a non-empty queue). */
        bool bSendPlay = false;
    };

    /** @brief The follower's status for the UI. */
    struct JamSyncStatus {
        /** State. */
        JamSyncState State = JamSyncState::Idle;
        /** Smoothed drift (local - expected), ms. */
        double DriftMs = 0.0;
        /** Rate in effect. */
        double Rate = 1.0;
        /** Hard-seek-only mode (fallback backend). */
        bool bHardSeekOnly = false;
        /** The current room item is unavailable here. */
        bool bUnavailableHere = false;
    };

    /**
     * @brief Makes the local player follow the room (10.6.2 to 10.6.7): pure decision logic,
     *        ticked by the JamClient thread (~10 Hz, plus exact wake-ups for scheduled starts).
     *
     * **Everyone** applies the room's discrete state: the item (Load, paused when a start is
     * scheduled), the scheduled start (Play exactly at `at_server_ms`, converted with the clock
     * offset), pause and seek. The next items are passed along so the next stream is
     * pre-resolved, and a transition loads the new item only LoadAheadMs before its scheduled
     * start, so the old track isn't cut early.
     *
     * **Guests** then correct drift against the host's pulse
     * (`pos_ms + (server_now - sampled_at_server_ms)`, when fresh) or else the playback
     * extrapolation, through DriftController. The **host** free-runs: it is the clock (its
     * pulse is read from its own sample clock), and auto-advances by asking for a skip
     * TransitionLead before the end, so the next track starts as this one ends.
     *
     * Unplayable here (region): nothing plays locally, the state says Unavailable, and the room
     * is still followed so the next item starts on time. Disconnected: up to 10 s open loop
     * (no new information, keep playing on the local clock), then Resyncing (no corrections
     * until a snapshot). Fallback backend: hard-seek-only.
     *
     * @note Jam thread only. No clocks of its own: tests drive it with simulated time.
     */
    class JamFollower {
    public:
        /** Disconnected longer than this: stop correcting (10.6.4). */
        static constexpr double OpenLoopMs = 10'000.0;
        /** A pulse older than this is ignored. */
        static constexpr double PulseFreshMs = 3'000.0;
        /** A transition loads the new item this long before its scheduled start. */
        static constexpr double LoadAheadMs = 400.0;
        /** A load that hasn't produced a playing item is retried after this long. */
        static constexpr double LoadRetryMs = 8'000.0;

        /** @param Config Drift thresholds. */
        explicit JamFollower(DriftConfig Config = {});

        /**
         * @brief One tick.
         * @param In Inputs.
         * @param Player Local playback (may be null: headless, decisions only).
         */
        JamFollowOutput Tick(const JamFollowInput& In, IJamPlayer* Player);

        /** @brief Status after the last tick. */
        const JamSyncStatus& GetStatus() const { return Status; }
        /** @brief Forget everything (left the room). */
        void Reset();

    private:
        /** Room item currently loaded (or being loaded) locally. */
        std::string LoadedItemId;
        /** Local time of that load request. */
        double LoadRequestedLocalMs = 0.0;
        /** Load attempts for LoadedItemId. */
        int LoadAttempts = 0;
        /** The room item that is unavailable here. */
        std::string UnavailableItemId;
        /** Last room playback applied (item, status, pos, at): a change is a room seek/pause/play. */
        JamPlayback AppliedPlayback;
        /** AppliedPlayback is meaningful. */
        bool bHasApplied = false;
        /** The scheduled start of AppliedPlayback was carried out. */
        bool bStartDone = false;
        /** Host: skip already requested for this item. */
        std::string SkipSentForItemId;
        /** Host: local time the last auto-play was requested. */
        double LastAutoPlayLocalMs = -1e18;
        /** Drift correction (guests). */
        DriftController Drift;
        /** Last status. */
        JamSyncStatus Status;
    };
} // namespace unsignedhx
