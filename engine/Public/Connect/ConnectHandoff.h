#pragma once
#include <cstdint>

namespace unsignedhx {
    /**
     * @brief The timing of a transfer (CONNECT.md "Transfer"), as pure functions.
     *
     * ```
     * sender S                         target T
     * transfer_offer (track, pos, queue) ->  loads items[0] PAUSED at pos (stream resolved, buffered)
     *                                  <-  transfer_ready (lead_ms: its own start latency)
     * start = now + max(lead, 300) + RTT,
     * pos   = S's position at start
     * transfer_commit (start, pos)     ->  seeks to pos (still paused)
     * at start: fade out over fade_ms  |  at start: play (late? skip ahead by the lateness)
     * then stop
     * ```
     * Both sides act on the same **server** time (each from its own ClockSync), so T's first sample
     * lands where S's audio is at that moment, and the fade overlaps instead of leaving silence.
     *
     * @note Pure; thread-safe.
     */
    namespace ConnectHandoff {
        /** Shortest lead between commit and start (covers a paused seek and the device's start latency). */
        inline constexpr std::int64_t MinLeadMs = 300;
        /** Longest lead we accept from a target. */
        inline constexpr std::int64_t MaxLeadMs = 5000;
        /** The sender's fade-out (overlaps the target's start). */
        inline constexpr std::int64_t FadeMs = 400;
        /** How long the sender waits for transfer_ready (the target resolves and buffers a stream). */
        inline constexpr double ReadyTimeoutMs = 12'000.0;
        /** How long the target waits for transfer_commit after transfer_ready. */
        inline constexpr double CommitTimeoutMs = 6'000.0;
        /** What a target asks for when it has no better estimate. */
        inline constexpr std::int64_t DefaultTargetLeadMs = 350;

        /** @brief When and where the target starts. */
        struct CommitPlan {
            /** Server time of the switch. */
            std::int64_t StartAtServerMs = 0;
            /** The sender's position at that time. */
            std::int64_t PosMs = 0;
        };

        /**
         * @brief The sender's plan once the target is ready.
         * @param ServerNowMs Sender's server time now.
         * @param SenderPosMs Sender's position now.
         * @param bPlaying The sender is playing (a paused transfer keeps the position).
         * @param TargetLeadMs transfer_ready's lead_ms.
         * @param RttMs The sender's best clock RTT (the commit's travel time to the target is about half).
         * @param DurationMs Track length (0 = unknown): the position never passes its end.
         */
        CommitPlan PlanCommit(std::int64_t ServerNowMs, std::int64_t SenderPosMs, bool bPlaying, std::int64_t TargetLeadMs, double RttMs, std::int64_t DurationMs);

        /** @brief What the target does with a commit. */
        struct StartPlan {
            /** How long to wait before playing (0 = now). */
            double WaitMs = 0.0;
            /** Where to start. */
            std::int64_t PosMs = 0;
        };

        /**
         * @brief The target's start, given its own server clock: wait until the switch, or, when the
         *        commit came late, start at once that much further in.
         */
        StartPlan PlanStart(std::int64_t StartAtServerMs, std::int64_t CommitPosMs, bool bPlaying, std::int64_t ServerNowMs);

        /**
         * @brief The sender's gain ElapsedMs into its fade (1 -> 0 on an equal-power curve, so the
         *        overlap with the target's start keeps the loudness about even).
         */
        float FadeGain(double ElapsedMs, std::int64_t FadeLengthMs);
    } // namespace ConnectHandoff
} // namespace unsignedhx
