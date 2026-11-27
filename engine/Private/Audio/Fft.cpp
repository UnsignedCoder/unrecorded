#include "engine/Public/Audio/Fft.h"

#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace unsignedhx {

Fft::Fft(const std::size_t InSize) : Size(std::bit_ceil(InSize < 2 ? std::size_t{2} : InSize)) {
    const int Bits = std::countr_zero(Size);
    BitReverse.resize(Size);
    for (std::size_t N = 0; N < Size; ++N) {
        std::uint32_t R = 0;
        for (int B = 0; B < Bits; ++B) {
            R |= ((static_cast<std::uint32_t>(N) >> B) & 1u) << (Bits - 1 - B);
        }
        BitReverse[N] = R;
    }
    CosTable.resize(Size / 2);
    SinTable.resize(Size / 2);
    for (std::size_t K = 0; K < Size / 2; ++K) {
        // Double precision for the tables: float sin/cos error would accumulate over log2(N) stages.
        const double Angle = 2.0 * std::numbers::pi * static_cast<double>(K) / static_cast<double>(Size);
        CosTable[K] = static_cast<float>(std::cos(Angle));
        SinTable[K] = static_cast<float>(-std::sin(Angle));
    }
}

bool Fft::Forward(std::span<float> Re, std::span<float> Im) const {
    if (Re.size() != Size || Im.size() != Size) {
        return false;
    }
    // Raw pointers in the loops: checked iterators made a Debug build ~10x slower, and the sizes
    // were checked above.
    float* const R = Re.data();
    float* const I = Im.data();
    const std::uint32_t* const Reverse = BitReverse.data();
    const float* const Cos = CosTable.data();
    const float* const Sin = SinTable.data();
    for (std::size_t N = 0; N < Size; ++N) {
        const std::size_t M = Reverse[N];
        if (M > N) {
            std::swap(R[N], R[M]);
            std::swap(I[N], I[M]);
        }
    }
    // Butterflies: span 2, 4, ..., N. Twiddle for position J in a span of Len is table[J * N / Len].
    for (std::size_t Len = 2; Len <= Size; Len <<= 1) {
        const std::size_t Half = Len / 2;
        const std::size_t Step = Size / Len;
        for (std::size_t Base = 0; Base < Size; Base += Len) {
            for (std::size_t J = 0; J < Half; ++J) {
                const float Wr = Cos[J * Step];
                const float Wi = Sin[J * Step];
                const std::size_t A = Base + J;
                const std::size_t B = A + Half;
                const float Tr = R[B] * Wr - I[B] * Wi;
                const float Ti = R[B] * Wi + I[B] * Wr;
                R[B] = R[A] - Tr;
                I[B] = I[A] - Ti;
                R[A] += Tr;
                I[A] += Ti;
            }
        }
    }
    return true;
}

} // namespace unsignedhx
