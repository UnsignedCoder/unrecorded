#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace unsignedhx {
    /**
     * @brief In-place iterative radix-2 complex FFT (our own, no dependency; ADR-0160).
     *
     * Built once for a power-of-two size: the bit-reversal permutation and the twiddle factors
     * are precomputed, so Forward() does no allocation and no trigonometry. Used by the
     * SpectrumAnalyzer at display rate on the UI tick, never on the audio thread.
     *
     * Convention: X[k] = Σ x[n]·e^(−2πi·kn/N), no scaling.
     *
     * @note Immutable after construction: Forward() may run on several threads with their own buffers.
     */
    class Fft {
    public:
        /**
         * @brief Precomputes the tables.
         * @param InSize Transform length; rounded up to a power of two, at least 2.
         */
        explicit Fft(std::size_t InSize);

        /** @brief The transform length N. */
        std::size_t GetSize() const { return Size; }

        /**
         * @brief Transforms (Re, Im) in place.
         * @param Re Real parts, N values.
         * @param Im Imaginary parts, N values (zeros for a real signal).
         * @return False (and nothing changed) if either span isn't exactly N long.
         */
        bool Forward(std::span<float> Re, std::span<float> Im) const;

    private:
        /** N. */
        std::size_t Size = 0;
        /** Bit-reversed index of every n. */
        std::vector<std::uint32_t> BitReverse;
        /** cos(2πk/N) and −sin(2πk/N) for k in [0, N/2). */
        std::vector<float> CosTable;
        std::vector<float> SinTable;
    };
} // namespace unsignedhx
