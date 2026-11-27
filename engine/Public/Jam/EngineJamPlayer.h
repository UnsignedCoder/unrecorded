#pragma once
#include <mutex>
#include <optional>

#include "engine/Public/Jam/JamFollower.h"
#include "engine/Public/Model/Models.h"
#include "engine/Public/Queue/QueueModel.h"

namespace unsignedhx {
    class PlaybackController;

    /** @brief A Jam track as the engine's Track (the UI's queue rows, the controller's loads). */
    Track ToEngineTrack(const JamTrack& Track);
    /** @brief An engine Track as a Jam track (queue_add). */
    JamTrack ToJamTrack(const Track& Song);

    /**
     * @brief IJamPlayer over the engine's PlaybackController and QueueModel (the app's player).
     *
     * During a Jam the local queue mirrors the room: the current item plus up to two upcoming
     * ones, so the controller's prefetcher downloads the next stream into the encrypted cache
     * ahead of the transition (10.6.5). Auto-advance is off and loads never skip an unplayable
     * item, so the room alone decides what plays. Shuffle and repeat are switched off for the
     * Jam and restored on Release.
     *
     * Position: the native backend's sample clock. The fallback publishes about once a second,
     * so its position is extrapolated from the last change while playing (it is hard-seek-only
     * anyway, 10.6.7).
     *
     * @note Thread-safe: every call queues a controller command; the extrapolation state is
     *       guarded by Mutex.
     */
    class EngineJamPlayer final : public IJamPlayer {
    public:
        /**
         * @param InController The engine's controller (must outlive this).
         * @param InQueue The engine's queue.
         */
        EngineJamPlayer(PlaybackController& InController, QueueModel& InQueue);

        JamLocalState GetLocalState() const override;
        void Load(const JamTrack& Track, const std::vector<JamTrack>& Upcoming, std::int64_t StartMs, bool bStartPaused) override;
        void Play() override;
        void Pause() override;
        void Seek(std::int64_t PositionMs) override;
        void SetRate(double Rate) override;
        void Stop() override;
        void Release() override;

    private:
        /** The controller. */
        PlaybackController& Controller;
        /** The queue. */
        QueueModel& Queue;
        /** Guards the fields below. */
        mutable std::mutex Mutex;
        /** Shuffle/repeat before the Jam took over (restored on Release). */
        std::optional<std::pair<bool, RepeatMode>> SavedModes;
        /** Fallback extrapolation: last reported position and when it changed (steady ms). */
        mutable std::int64_t LastReportedMs = -1;
        mutable double LastReportedAtMs = 0.0;
    };
} // namespace unsignedhx
