#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

// C4324 "structure was padded": intended. The counters sit on their own cache lines so the audio
// callback and the reader don't false-share.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

namespace unsignedhx {
    /**
     * @brief Lock-free, overwriting single-producer ring of mono samples for the visualizer
     *        (docs/engine/AUDIO_PIPELINE.md "Audio tap").
     *
     * The real-time audio callback is the only producer: it downmixes what it is about to hand
     * the device (post-mix, pre-volume) and appends it, overwriting the oldest samples. It never
     * waits, locks, allocates or logs, and it never learns whether anyone reads. A reader that
     * falls behind loses old samples, which is what a visualizer wants (only the newest window
     * matters), so there is no back-pressure on the audio thread.
     *
     * Readers copy the newest N samples with ReadLatest(). The copy is checked like a seqlock:
     * the producer announces how far it is about to write (`Claimed`) before it touches the
     * buffer and publishes `Written` after, so a reader can tell afterwards whether any slot it
     * copied was overwritten mid-copy (an overrun) and drop that frame.
     *
     * **Cost when off.** The producer side is gated by IsEnabled(): one relaxed atomic load per
     * audio callback when the visualizer is off or minimised.
     *
     * @note Locking rule: no locks. One producer (the audio callback). Any number of readers,
     *       but each reader must be a single thread at a time (ReadLatest is const and only
     *       reads). Elements are `std::atomic<float>` with relaxed order, so the concurrent
     *       read of a slot being overwritten is defined behaviour (and detected).
     */
    class AudioTap {
    public:
        /** Ring size in mono samples: about 186 ms at 44.1 kHz, room for a 2048-sample window plus callbacks. */
        static constexpr std::size_t Capacity = 8192;

        // --- Control (any thread) ---
        /** @brief Turns the producer side on or off. Off: the audio callback skips the tap entirely. */
        void SetEnabled(const bool bEnabled) { bTapEnabled.store(bEnabled, std::memory_order_relaxed); }
        /** @brief True while the audio callback copies into the ring. */
        bool IsEnabled() const { return bTapEnabled.load(std::memory_order_relaxed); }
        /** @brief Sample rate of the samples being pushed (set by the Player on Load). */
        void SetSampleRate(const std::uint32_t Rate) { SampleRate.store(Rate, std::memory_order_relaxed); }
        /** @brief Sample rate of the samples in the ring. */
        std::uint32_t GetSampleRate() const { return SampleRate.load(std::memory_order_relaxed); }

        // --- Producer (the audio callback only) ---
        /**
         * @brief Appends interleaved frames downmixed to mono (channel mean). Real-time safe.
         * @param Interleaved Frames × Channels samples.
         * @param Frames Number of frames.
         * @param Channels Channels per frame (1 or more).
         */
        void Push(const float* Interleaved, std::size_t Frames, const std::uint32_t Channels) noexcept {
            if (Frames == 0 || Channels == 0) {
                return;
            }
            // Only the newest Capacity frames can survive anyway.
            if (Frames > Capacity) {
                Interleaved += (Frames - Capacity) * Channels;
                Frames = Capacity;
            }
            const std::uint64_t W = Written.load(std::memory_order_relaxed);
            Claimed.store(W + Frames, std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            const float Scale = 1.0f / static_cast<float>(Channels);
            for (std::size_t F = 0; F < Frames; ++F) {
                float Sum = 0.0f;
                for (std::uint32_t C = 0; C < Channels; ++C) {
                    Sum += Interleaved[F * Channels + C];
                }
                Buffer[(W + F) & Mask].store(Sum * Scale, std::memory_order_relaxed);
            }
            Written.store(W + Frames, std::memory_order_release);
        }

        // --- Consumer ---
        /**
         * @brief Copies the newest Count samples into Out, oldest first.
         * @param Out Room for Count samples.
         * @param Count At most Capacity.
         * @param OutWriteCount The producer's total sample count at the copy (unchanged = no new audio).
         * @return False when fewer than Count samples were ever pushed, Count is too large, or the
         *         producer overwrote part of the copy while it was made (an overrun; Out is garbage).
         */
        bool ReadLatest(float* Out, const std::size_t Count, std::uint64_t& OutWriteCount) const noexcept {
            const std::uint64_t W = Written.load(std::memory_order_acquire);
            OutWriteCount = W;
            if (Count > Capacity || W < Count) {
                return false;
            }
            const std::uint64_t Start = W - Count;
            for (std::size_t I = 0; I < Count; ++I) {
                Out[I] = Buffer[(Start + I) & Mask].load(std::memory_order_relaxed);
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            // A slot of [Start, W) is overwritten only once the producer has claimed past Start + Capacity.
            return Claimed.load(std::memory_order_relaxed) - Start <= Capacity;
        }
        /** @brief Total samples pushed since construction (monotonic). */
        std::uint64_t GetWriteCount() const { return Written.load(std::memory_order_acquire); }

    private:
        static constexpr std::size_t Mask = Capacity - 1;
        static_assert((Capacity & Mask) == 0, "Capacity must be a power of two");

        /** The samples; slot = index & Mask. Relaxed atomics: see the class note. */
        std::array<std::atomic<float>, Capacity> Buffer{};
        /** Samples published (producer writes, release). */
        alignas(64) std::atomic<std::uint64_t> Written{0};
        /** Samples the producer is about to have written (set before the buffer writes). */
        alignas(64) std::atomic<std::uint64_t> Claimed{0};
        /** Producer gate (the visualizer is on and visible). */
        alignas(64) std::atomic<bool> bTapEnabled{false};
        /** Rate of the pushed samples. */
        std::atomic<std::uint32_t> SampleRate{44100};
    };
} // namespace unsignedhx

#ifdef _MSC_VER
#pragma warning(pop)
#endif
