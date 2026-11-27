#pragma once
#include <complex>
#include <cstddef>
#include <vector>

namespace unsignedhx {
    /**
     * @brief In-place iterative radix-2 complex FFT of one fixed power-of-two size.
     *
     * The drift meter cross-correlates 2-second windows over a ±1 s lag range, which at
     * 8 kHz is a 32768-point transform per window. A direct correlation would cost
     * roughly 16000 x 16000 multiply-adds per window; the FFT does it in a few
     * milliseconds. Twiddle factors and the bit-reversal permutation are computed once
     * in the constructor so repeated transforms of the same size do no trigonometry.
     *
     * @note Not thread-safe to share between threads while transforming (it holds no
     *       mutable state, but callers own the buffers). One instance per size is enough.
     * @warning Size must be a power of two and at least 2; IsValid() reports otherwise.
     */
    class Fft {
    public:
        /**
         * @brief Precomputes twiddles and the bit-reversal table for one size.
         * @param Size Transform length, a power of two (>= 2).
         */
        explicit Fft(std::size_t Size);

        // --- Transforms ---

        /** @brief True when the size given to the constructor is a usable power of two. */
        bool IsValid() const { return bValid; }

        /** @brief Transform length this instance was built for. */
        std::size_t GetSize() const { return Size; }

        /**
         * @brief Forward transform, X[k] = sum x[n] e^{-2 pi i k n / N}, in place.
         * @param Data Buffer of exactly GetSize() elements; ignored when the size differs.
         */
        void Forward(std::vector<std::complex<double>>& Data) const;

        /**
         * @brief Inverse transform including the 1/N scale, in place.
         * @param Data Buffer of exactly GetSize() elements; ignored when the size differs.
         */
        void Inverse(std::vector<std::complex<double>>& Data) const;

        /** @brief Smallest power of two that is >= Value (and >= 2). */
        static std::size_t NextPowerOfTwo(std::size_t Value);

    private:
        /** @brief Shared butterfly passes; bInverse selects the conjugate twiddles. */
        void Transform(std::vector<std::complex<double>>& Data, bool bInverse) const;

        /** Transform length. */
        std::size_t Size = 0;
        /** e^{-2 pi i k / N} for k in [0, N/2). */
        std::vector<std::complex<double>> Twiddles;
        /** Bit-reversed index of each position. */
        std::vector<std::size_t> BitReverse;
        /** Size was a power of two >= 2. */
        bool bValid = false;
    };
} // namespace unsignedhx
