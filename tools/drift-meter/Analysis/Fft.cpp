#include "tools/drift-meter/Analysis/Fft.h"

#include <cmath>
#include <numbers>
#include <utility>

namespace unsignedhx {
    Fft::Fft(const std::size_t InSize) : Size(InSize) {
        bValid = Size >= 2 && (Size & (Size - 1)) == 0;
        if (!bValid) {
            return;
        }

        Twiddles.resize(Size / 2);
        for (std::size_t K = 0; K < Size / 2; ++K) {
            const double Angle = -2.0 * std::numbers::pi * static_cast<double>(K) / static_cast<double>(Size);
            Twiddles[K] = {std::cos(Angle), std::sin(Angle)};
        }

        std::size_t Bits = 0;
        while ((std::size_t{1} << Bits) < Size) {
            ++Bits;
        }
        BitReverse.resize(Size);
        for (std::size_t I = 0; I < Size; ++I) {
            std::size_t Reversed = 0;
            for (std::size_t B = 0; B < Bits; ++B) {
                if ((I >> B) & 1U) {
                    Reversed |= std::size_t{1} << (Bits - 1 - B);
                }
            }
            BitReverse[I] = Reversed;
        }
    }

    void Fft::Forward(std::vector<std::complex<double>>& Data) const {
        Transform(Data, false);
    }

    void Fft::Inverse(std::vector<std::complex<double>>& Data) const {
        Transform(Data, true);
        if (!bValid || Data.size() != Size) {
            return;
        }
        const double Scale = 1.0 / static_cast<double>(Size);
        for (auto& Value : Data) {
            Value *= Scale;
        }
    }

    std::size_t Fft::NextPowerOfTwo(const std::size_t Value) {
        std::size_t Power = 2;
        while (Power < Value) {
            Power <<= 1U;
        }
        return Power;
    }

    void Fft::Transform(std::vector<std::complex<double>>& Data, const bool bInverse) const {
        if (!bValid || Data.size() != Size) {
            return;
        }

        for (std::size_t I = 0; I < Size; ++I) {
            const std::size_t J = BitReverse[I];
            if (I < J) {
                std::swap(Data[I], Data[J]);
            }
        }

        for (std::size_t Length = 2; Length <= Size; Length <<= 1U) {
            const std::size_t Half = Length / 2;
            const std::size_t Stride = Size / Length;
            for (std::size_t Start = 0; Start < Size; Start += Length) {
                for (std::size_t K = 0; K < Half; ++K) {
                    const std::complex<double> Twiddle = bInverse ? std::conj(Twiddles[K * Stride]) : Twiddles[K * Stride];
                    const std::complex<double> Odd = Data[Start + K + Half] * Twiddle;
                    const std::complex<double> Even = Data[Start + K];
                    Data[Start + K] = Even + Odd;
                    Data[Start + K + Half] = Even - Odd;
                }
            }
        }
    }
} // namespace unsignedhx
