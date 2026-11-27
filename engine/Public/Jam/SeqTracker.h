#pragma once
#include <cstdint>

#include "engine/Public/Jam/JamProtocol.h"

namespace unsignedhx {
    /**
     * @brief The client's seq rule (ADR-0066): detects missed state broadcasts.
     *
     * The first `state_snapshot` sets the baseline. After it, a state broadcast must be exactly
     * `last + 1`; volatile and private messages carry the current value. Anything showing a
     * `seq > last + 1` (or, for volatile/private, `seq > last`) means a state broadcast was
     * missed: the caller sends `resync` and drops state broadcasts until the snapshot arrives.
     *
     * @note Not thread-safe: Jam thread only.
     */
    class SeqTracker {
    public:
        /** @brief What to do with one frame. */
        enum class Verdict : std::uint8_t {
            /** Apply it. */
            Apply,
            /** A gap: send resync (once) and drop this frame if it is a state broadcast. */
            Gap,
            /** Drop it: an old or duplicate state broadcast, or one that a pending resync covers. */
            Drop,
        };

        /** @brief New connection: no baseline until the next snapshot. */
        void Reset();
        /** @brief A state_snapshot arrived: Seq is the new baseline, any pending resync is done. */
        void OnSnapshot(std::uint64_t Seq);
        /**
         * @brief Classifies a non-snapshot frame.
         * @param Kind How the event counts (JamProtocol::SeqKindOf).
         * @param Seq Its seq.
         */
        Verdict OnFrame(JamSeqKind Kind, std::uint64_t Seq);

        /** @brief True while a resync was requested and its snapshot hasn't arrived. */
        bool IsAwaitingSnapshot() const { return bAwaitingSnapshot; }
        /** @brief True after the first snapshot of this connection. */
        bool HasBaseline() const { return bHasBaseline; }
        /** @brief Last applied seq. */
        std::uint64_t GetLast() const { return Last; }

    private:
        /** Last state broadcast applied (or the snapshot's seq). */
        std::uint64_t Last = 0;
        /** A snapshot set the baseline. */
        bool bHasBaseline = false;
        /** A gap was reported; waiting for the resync snapshot. */
        bool bAwaitingSnapshot = false;
    };
} // namespace unsignedhx
