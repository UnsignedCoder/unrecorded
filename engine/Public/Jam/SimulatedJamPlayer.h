#pragma once
#include <functional>
#include <mutex>
#include <set>
#include <string>

#include "engine/Public/Jam/JamFollower.h"

namespace unsignedhx {
    /**
     * @brief A silent IJamPlayer with a virtual sample clock: headless `ytm-cli jam-client`
     *        participants, the follower unit tests and the Jam integration tests (10.8.1).
     *
     * Position advances with the injected clock times the playback rate while playing; a load
     * completes after LoadLatencyMs; videos in the unavailable set fail like a region-blocked
     * track; ClockSkewPpm models a sound card running fast or slow, which is what the drift
     * controller exists to absorb.
     *
     * @note Thread-safe (one mutex). The clock function must be monotonic.
     */
    class SimulatedJamPlayer final : public IJamPlayer {
    public:
        /** @param InNow Clock in ms (defaults to the steady clock). */
        explicit SimulatedJamPlayer(std::function<double()> InNow = {});

        JamLocalState GetLocalState() const override;
        void Load(const JamTrack& Track, const std::vector<JamTrack>& Upcoming, std::int64_t StartMs, bool bStartPaused) override;
        void Play() override;
        void Pause() override;
        void Seek(std::int64_t PositionMs) override;
        void SetRate(double Rate) override;
        void Stop() override;
        void Release() override;

        // --- Test controls ---
        /** @brief Loads take this long (ms). */
        void SetLoadLatencyMs(double Ms);
        /** @brief Seeks freeze the clock this long (decoder refill). */
        void SetSeekLatencyMs(double Ms);
        /** @brief The local clock runs this many ppm fast (positive) or slow. */
        void SetClockSkewPpm(double Ppm);
        /** @brief Loads of this video fail as RegionRestricted. */
        void MarkUnavailable(const std::string& VideoId);
        /** @brief Jumps the position (simulate a glitch). */
        void NudgeMs(double DeltaMs);
        /** @brief Counters for assertions. */
        int GetLoadCount() const;
        int GetSeekCount() const;
        /** @brief Loads of the upcoming items passed with the last Load (pre-resolve). */
        std::vector<std::string> GetLastUpcoming() const;
        /** @brief Rate control on/off (off = like the fallback backend). */
        void SetRateControl(bool bEnabled);

    private:
        /** Advances Position to now (under Mutex). */
        void Advance() const;

        std::function<double()> Now;
        mutable std::mutex Mutex;
        std::string VideoId;
        std::int64_t DurationMs = 0;
        mutable double PositionMs = 0.0;
        mutable double LastAt = 0.0;
        mutable PlayerState State = PlayerState::Idle;
        mutable double LoadDoneAt = 0.0;
        mutable bool bPlayAfterLoad = false;
        mutable double FrozenUntil = 0.0;
        double Rate = 1.0;
        double SkewPpm = 0.0;
        double LoadLatency = 50.0;
        double SeekLatency = 0.0;
        bool bRateControl = true;
        ErrorCode LastError = ErrorCode::None;
        std::string LastErrorVideo;
        std::set<std::string> Unavailable;
        std::vector<std::string> LastUpcoming;
        int Loads = 0;
        int Seeks = 0;
    };
} // namespace unsignedhx
