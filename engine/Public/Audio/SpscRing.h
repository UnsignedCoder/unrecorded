#pragma once
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

// C4324 "structure was padded": intended. The indexes sit on separate cache lines so the decode
// thread and the audio callback don't false-share.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

namespace unsignedhx {
    /**
     * @brief Lock-free single-producer/single-consumer ring of floats.
     *
     * The decode thread produces and the real-time audio callback consumes. Neither side
     * blocks, locks or allocates after construction, which is what makes it safe to use
     * from the audio callback.
     *
     * Flushing (seek, stop) is done **by the consumer**: the producer requests it, and the
     * consumer jumps its read index to the write index on its next callback. That keeps
     * the SPSC invariant: only the consumer ever moves ReadIndex.
     *
     * @note Capacity is rounded up to a power of two.
     */
    class SpscRing {
    public:
        explicit SpscRing(std::size_t MinCapacity) : Buffer(std::bit_ceil(MinCapacity)), Mask(Buffer.size() - 1) {}

        /** @brief Producer: writes up to Count samples; returns how many fit. */
        std::size_t Write(const float* Data, const std::size_t Count) {
            const std::size_t W = WriteIndex.load(std::memory_order_relaxed);
            const std::size_t R = ReadIndex.load(std::memory_order_acquire);
            const std::size_t Free = Buffer.size() - (W - R);
            const std::size_t N = Count < Free ? Count : Free;
            for (std::size_t I = 0; I < N; ++I) {
                Buffer[(W + I) & Mask] = Data[I];
            }
            WriteIndex.store(W + N, std::memory_order_release);
            return N;
        }

        /** @brief Consumer: reads up to Count samples; returns how many were available. Honours pending flushes. */
        std::size_t Read(float* Out, const std::size_t Count) {
            if (FlushRequested.load(std::memory_order_acquire)) {
                ReadIndex.store(WriteIndex.load(std::memory_order_acquire), std::memory_order_release);
                Flushes.fetch_add(1, std::memory_order_relaxed);
                FlushRequested.store(false, std::memory_order_release);
            }
            const std::size_t R = ReadIndex.load(std::memory_order_relaxed);
            const std::size_t W = WriteIndex.load(std::memory_order_acquire);
            const std::size_t Available = W - R;
            const std::size_t N = Count < Available ? Count : Available;
            for (std::size_t I = 0; I < N; ++I) {
                Out[I] = Buffer[(R + I) & Mask];
            }
            ReadIndex.store(R + N, std::memory_order_release);
            return N;
        }

        /** @brief Producer: asks the consumer to discard everything buffered so far. */
        void RequestFlush() { FlushRequested.store(true, std::memory_order_release); }
        /** @brief True until the consumer has performed the requested flush. */
        bool IsFlushPending() const { return FlushRequested.load(std::memory_order_acquire); }
        /** @brief Samples currently buffered (approximate from other threads). */
        std::size_t Size() const { return WriteIndex.load(std::memory_order_acquire) - ReadIndex.load(std::memory_order_acquire); }
        /** @brief Number of flushes performed so far (consumer uses it to reset downstream state such as resampler history). */
        std::uint64_t GetFlushCount() const { return Flushes.load(std::memory_order_relaxed); }
        /** @brief Total capacity in samples. */
        std::size_t Capacity() const { return Buffer.size(); }

    private:
        std::vector<float> Buffer;
        std::size_t Mask;
        alignas(64) std::atomic<std::size_t> WriteIndex{0};
        alignas(64) std::atomic<std::size_t> ReadIndex{0};
        alignas(64) std::atomic<bool> FlushRequested{false};
        std::atomic<std::uint64_t> Flushes{0};
    };
} // namespace unsignedhx

#ifdef _MSC_VER
#pragma warning(pop)
#endif
