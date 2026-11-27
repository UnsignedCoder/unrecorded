#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>

namespace unsignedhx {
    /**
     * @brief Client side of Jam clock sync (JAM_CLIENT_SYNC.md "Clock sync", 10.5): maps the local
     *        steady clock to server time from ping/pong samples.
     *
     * Per pong: `RTT = t1 - t0`, `offset = server_time_ms - (t1 - RTT/2)`. A sample's error is at
     * most RTT/2, so the minimum-RTT sample of the last 16 wins (NTP-style). Samples with an RTT
     * over 1 s are dropped. When a newly picked offset moves by more than 20 ms, the applied
     * offset slews towards it at 1 ms per 100 ms of local time instead of jumping, so the
     * DriftController never sees a fake step; smaller moves apply at once.
     *
     * `ServerNow(local) = local + offset`. All times are milliseconds as doubles; local time is
     * the engine's steady clock (never the wall clock).
     *
     * @note Not thread-safe: owned and used by the Jam thread only.
     */
    class ClockSync {
    public:
        /** Samples kept. */
        static constexpr std::size_t WindowSize = 16;
        /** Samples with a larger RTT are ignored. */
        static constexpr double MaxRttMs = 1000.0;
        /** Offset moves above this slew; smaller ones jump. */
        static constexpr double SlewThresholdMs = 20.0;
        /** Slew speed: ms of offset per ms of local time (1 ms per 100 ms). */
        static constexpr double SlewRate = 0.01;

        /**
         * @brief Adds one pong.
         * @param T0LocalMs Local time the ping was sent (the ping's client_ts).
         * @param T1LocalMs Local time the pong arrived.
         * @param ServerTimeMs The pong's server_time_ms.
         * @return False if the sample was rejected (negative or over-limit RTT).
         */
        bool AddSample(double T0LocalMs, double T1LocalMs, double ServerTimeMs);

        /** @brief True once at least one sample was accepted. */
        bool HasOffset() const { return bHasApplied; }

        /**
         * @brief Applied offset at local time LocalMs, advancing the slew. Call with
         *        non-decreasing LocalMs.
         */
        double OffsetAt(double LocalMs);

        /** @brief Server time at local time LocalMs (advances the slew like OffsetAt). */
        double ServerNow(double LocalMs) { return LocalMs + OffsetAt(LocalMs); }

        /** @brief Local time at which the server clock reads ServerMs (uses the applied offset, no slew step). */
        double ToLocal(double ServerMs) const { return ServerMs - Applied; }

        /** @brief The offset the best sample asks for (what the slew converges to). */
        double GetTargetOffset() const { return Target; }
        /** @brief RTT of the sample in use (diagnostics), 0 before the first. */
        double GetBestRttMs() const { return BestRtt; }
        /** @brief Samples in the window. */
        std::size_t GetSampleCount() const { return Samples.size(); }

        /** @brief Forgets everything (a different server). */
        void Reset();

    private:
        /** One accepted pong. */
        struct Sample {
            double OffsetMs = 0.0;
            double RttMs = 0.0;
        };

        /** The last WindowSize samples, oldest first. */
        std::deque<Sample> Samples;
        /** Offset currently applied. */
        double Applied = 0.0;
        /** Offset of the minimum-RTT sample. */
        double Target = 0.0;
        /** RTT of that sample. */
        double BestRtt = 0.0;
        /** Local time of the last slew step. */
        double LastSlewLocalMs = 0.0;
        /** Slewing towards Target (the last pick moved by more than the threshold). */
        bool bSlewing = false;
        /** At least one sample applied. */
        bool bHasApplied = false;
    };
} // namespace unsignedhx
