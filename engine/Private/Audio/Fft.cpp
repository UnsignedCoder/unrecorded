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
    for (std::size_t N = 0; N < Size; ++N) {
        const std::size_t R = BitReverse[N];
        if (R > N) {
            std::swap(Re[N], Re[R]);
            std::swap(Im[N], Im[R]);
        }
    }
    // Butterflies: span 2, 4, ..., N. Twiddle for position J in a span of Len is table[J * N / Len].
    for (std::size_t Len = 2; Len <= Size; Len <<= 1) {
        const std::size_t Half = Len / 2;
        const std::size_t Step = Size / Len;
        for (std::size_t Base = 0; Base < Size; Base += Len) {
            for (std::size_t J = 0; J < Half; ++J) {
                const float Wr = CosTable[J * Step];
                const float Wi = SinTable[J * Step];
                const std::size_t A = Base + J;
                const std::size_t B = A + Half;
                const float Tr = Re[B] * Wr - Im[B] * Wi;
                const float Ti = Re[B] * Wi + Im[B] * Wr;
                Re[B] = Re[A] - Tr;
                Im[B] = Im[A] - Ti;
                Re[A] += Tr;
                Im[A] += Ti;
            }
        }
    }
    return true;
}

} // namespace unsignedhx
