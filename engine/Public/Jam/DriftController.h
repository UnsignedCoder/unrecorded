#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace unsignedhx {
    /** @brief DriftController tuning (JAM_CLIENT_SYNC.md "DriftController"). */
    struct DriftConfig {
        /** Below this (smoothed) drift nothing happens. */
        double DeadbandMs = 50.0;
        /** Correction stops once the drift is back under this (hysteresis, so it doesn't flap at 50 ms). */
        double ExitMs = 20.0;
        /** Above this the guest hard-seeks. */
        double HardSeekMs = 300.0;
        /** Rate correction cap (±2%, the RateController's range used by the Jam). */
        double MaxRateDelta = 0.02;
        /** The rate aims to close the drift in this time; the cap above bounds it. */
        double ConvergeSeconds = 1.5;
        /** After a seek, measurements are ignored this long (the decoder refills, the clock settles). */
        double SettleMs = 1200.0;
        /** Median window over drift samples. */
        std::size_t Window = 5;
        /** Fallback backend: no rate control, hard seeks only (10.6.7). */
        bool bHardSeekOnly = false;
    };

    /** @brief Controller state, for the UI and logs. */
    enum class DriftState : std::uint8_t {
        /** Under the deadband. */
        InSync,
        /** Rate-correcting (50 to 300 ms). */
        Correcting,
        /** A seek was issued and is settling. */
        Seeking,
    };

    /** @brief What the caller should do after one measurement. */
    struct DriftDecision {
        /** Action kind. */
        enum class Kind : std::uint8_t { None, SetRate, Seek };
        /** What to do. */
        Kind Action = Kind::None;
        /** New playback rate (SetRate; 1.0 = normal). */
        double Rate = 1.0;
        /** Seek target in media ms (Seek). */
        std::int64_t SeekToMs = 0;
        /** State after this measurement. */
        DriftState State = DriftState::InSync;
        /** Smoothed drift (local - expected; positive = local is ahead). */
        double SmoothedDriftMs = 0.0;
    };

    /**
     * @brief The guest's drift correction (10.6.3): under 50 ms nothing, 50 to 300 ms a playback
     *        rate within ±2%, over 300 ms a hard seek.
     *
     * Each measurement is `drift = local position - expected position`. The median of the last
     * Window samples is what the thresholds see, so one late pulse doesn't trigger a seek. A hard
     * seek needs the whole middle pair past HardSeekMs (with two samples: both of them), since
     * the median of an even count is a mean that one stale pulse can drag over the limit.
     * Correction starts above DeadbandMs and keeps going until the drift is under ExitMs. The
     * rate is proportional: `1 - drift / ConvergeSeconds`, clamped to ±MaxRateDelta. At the cap
     * a 2% change removes 20 ms per second, so 50 ms closes in about 2.5 s and 300 ms in 15 s.
     *
     * Hard seeks aim ahead by an adaptive SeekLeadMs: after the settle time, the residual drift
     * of the first measurement adjusts it (half the error per seek, 0 to 1000 ms), which learns
     * the backend's seek latency (decoder refill, the fallback's player).
     *
     * @note Not thread-safe: Jam thread only. Pure logic: no clocks of its own, so the tests
     *       drive it with simulated time.
     */
    class DriftController {
    public:
        /** @param InConfig Thresholds. */
        explicit DriftController(DriftConfig InConfig = {});

        /**
         * @brief One measurement.
         * @param DriftMs local - expected (ms).
         * @param ExpectedMs Where the guest should be now (media ms): the seek base.
         * @param NowLocalMs Local steady time.
         * @param CurrentRate The rate in effect (to avoid re-sending the same one).
         */
        DriftDecision Update(double DriftMs, double ExpectedMs, double NowLocalMs, double CurrentRate);

        /** @brief Forgets the samples (new track, pause, seek by the room). The seek lead is kept. */
        void Reset();
        /** @brief Switches hard-seek-only mode (backend changed). */
        void SetHardSeekOnly(bool bEnabled) { Config.bHardSeekOnly = bEnabled; }
        /** @brief Current state. */
        DriftState GetState() const { return State; }
        /** @brief The learned seek lead. */
        double GetSeekLeadMs() const { return SeekLeadMs; }
        /** @brief Thresholds in use. */
        const DriftConfig& GetConfig() const { return Config; }

    private:
        /** The two middle samples of the filled part of the window (equal for an odd count). */
        struct MiddlePair {
            /** Lower middle sample. */
            double Low = 0.0;
            /** Upper middle sample. */
            double High = 0.0;
        };
        /** Middle pair of the filled part of the window: their mean is the median. */
        MiddlePair Middle() const;

        /** Thresholds. */
        DriftConfig Config;
        /** Ring of recent drift samples. */
        std::array<double, 16> Recent{};
        /** Samples in Recent (≤ Config.Window). */
        std::size_t Count = 0;
        /** Next write index in Recent. */
        std::size_t Next = 0;
        /** Current state. */
        DriftState State = DriftState::InSync;
        /** Local time the last seek was issued. */
        double SeekAtLocalMs = 0.0;
        /** The first measurement after a seek's settle time adjusts SeekLeadMs. */
        bool bLearnLead = false;
        /** Added to seek targets to cover seek latency. */
        double SeekLeadMs = 0.0;
    };
} // namespace unsignedhx
