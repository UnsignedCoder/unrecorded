#include "engine/Public/Audio/SpectrumAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "engine/Public/Audio/AudioTap.h"

namespace unsignedhx {

namespace {
    /** dB that maps to 0 and to 1 (a full-scale sine is 0 dB; music sits around -30 to -50). */
    constexpr float FloorDb = -70.0f;
    constexpr float CeilDb = -6.0f;
    /** Beat detector: how far above its running average the bass must rise, the bass floor, the refractory time. */
    constexpr float BeatRise = 0.10f;
    constexpr float BeatFloor = 0.30f;
    constexpr float BeatRefractorySeconds = 0.28f;
    constexpr float BeatDecaySeconds = 0.18f;
    constexpr float BassAverageSeconds = 0.12f; // short: a held bass note must not re-trigger
    /** Upper edge of the bass the beat listens to. */
    constexpr float BassMaxHz = 160.0f;

    /** One-pole coefficient for a time constant. */
    float Coefficient(const float DeltaSeconds, const float TauSeconds) {
        return TauSeconds <= 0.0f ? 1.0f : 1.0f - std::exp(-DeltaSeconds / TauSeconds);
    }
    /** Clamps a frame interval: a stall must not make the smoothing jump, a 0 must not freeze it. */
    float ClampDelta(const float DeltaSeconds) {
        return std::clamp(DeltaSeconds, 1.0f / 480.0f, 0.1f);
    }
} // namespace

SpectrumAnalyzer::SpectrumAnalyzer() : Hann(FftSize), Re(FftSize), Im(FftSize), Staging(FftSize) {
    for (std::size_t N = 0; N < FftSize; ++N) {
        Hann[N] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(N) / static_cast<double>(FftSize - 1)));
    }
    MapBands(44100.0f);
}

float SpectrumAnalyzer::GetBandLowHz(const std::size_t Band) {
    return MinHz * std::pow(MaxHz / MinHz, static_cast<float>(Band) / static_cast<float>(AudioSpectrum::BandCount));
}

float SpectrumAnalyzer::GetBandHighHz(const std::size_t Band) {
    return GetBandLowHz(Band + 1);
}

void SpectrumAnalyzer::Reset() {
    RawBands.fill(0.0f);
    Current = AudioSpectrum{};
    BassAverage = 0.0f;
    SinceBeatSeconds = 1.0f;
    bLastLive = false;
}

void SpectrumAnalyzer::MapBands(const float SampleRate) {
    MappedRate = SampleRate;
    const float BinHz = SampleRate / static_cast<float>(FftSize);
    const auto LastBin = static_cast<std::uint32_t>(FftSize / 2 - 1);
    BassBands = 0;
    for (std::size_t B = 0; B < AudioSpectrum::BandCount; ++B) {
        const float Low = GetBandLowHz(B);
        const float High = GetBandHighHz(B);
        const float Centre = std::sqrt(Low * High);
        BandBins& Out = Bins[B];
        Out.TiltDb = 3.0f * std::log2(Centre / 1000.0f);
        // Bins whose centre frequency lies in [Low, High).
        const auto First = static_cast<std::uint32_t>(std::ceil(Low / BinHz));
        const auto Past = static_cast<std::uint32_t>(std::ceil(High / BinHz));
        if (Past > First) {
            Out.First = std::min(First, LastBin);
            Out.Last = std::min(Past - 1, LastBin);
            Out.Lerp = -1.0f;
        } else {
            // Narrower than a bin (the lowest bands): interpolate the magnitude at the centre.
            const float Position = Centre / BinHz;
            Out.First = std::min(static_cast<std::uint32_t>(Position), LastBin - 1);
            Out.Last = Out.First + 1;
            Out.Lerp = std::clamp(Position - static_cast<float>(Out.First), 0.0f, 1.0f);
        }
        if (High <= BassMaxHz) {
            BassBands = B + 1;
        }
    }
    BassBands = std::max<std::size_t>(BassBands, 1);
}

const AudioSpectrum& SpectrumAnalyzer::Update(const AudioTap& Tap, const float DeltaSeconds) {
    std::uint64_t Count = 0;
    const bool bCopied = Tap.ReadLatest(Staging.data(), FftSize, Count);
    if (Count == LastWriteCount || Count < FftSize) {
        LastWriteCount = Count;
        bLastLive = false;
        return Decay(DeltaSeconds);
    }
    const std::uint64_t Fresh = Count - LastWriteCount;
    LastWriteCount = Count;
    if (!bCopied) {
        return Current; // the audio thread lapped the copy: hold this one frame
    }
    // Coming back from silence (pause, tap just enabled): samples older than the new ones are
    // from before the gap and would flash a stale spectrum for a frame.
    if (!bLastLive && Fresh < FftSize) {
        std::fill(Staging.begin(), Staging.begin() + static_cast<std::ptrdiff_t>(FftSize - Fresh), 0.0f);
    }
    bLastLive = true;
    return Analyze(Staging, static_cast<float>(Tap.GetSampleRate()), DeltaSeconds);
}

const AudioSpectrum& SpectrumAnalyzer::Analyze(const std::span<const float> Window, const float SampleRate, float DeltaSeconds) {
    DeltaSeconds = ClampDelta(DeltaSeconds);
    if (SampleRate > 0.0f && SampleRate != MappedRate) {
        MapBands(SampleRate);
    }
    const std::size_t N = std::min(Window.size(), FftSize);
    const std::size_t Pad = FftSize - N;
    std::fill(Re.begin(), Re.begin() + static_cast<std::ptrdiff_t>(Pad), 0.0f);
    std::copy(Window.end() - static_cast<std::ptrdiff_t>(N), Window.end(), Re.begin() + static_cast<std::ptrdiff_t>(Pad));

    // Raw pointers in the per-sample loops: checked iterators cost ~10x in a Debug build.
    float* const R = Re.data();
    float* const I = Im.data();
    const float* const HannCoefficients = Hann.data();

    // Levels from the newest samples, before windowing.
    float SumSquares = 0.0f;
    float RawPeak = 0.0f;
    for (std::size_t K = FftSize - LevelWindow; K < FftSize; ++K) {
        SumSquares += R[K] * R[K];
        RawPeak = std::max(RawPeak, std::abs(R[K]));
    }
    const float Rms = std::sqrt(SumSquares / static_cast<float>(LevelWindow));
    const float RawRms = std::clamp((20.0f * std::log10(Rms + 1e-9f) + 60.0f) / 60.0f, 0.0f, 1.0f);

    for (std::size_t K = 0; K < FftSize; ++K) {
        R[K] *= HannCoefficients[K];
        I[K] = 0.0f;
    }
    Transform.Forward(Re, Im);

    // A Hann-windowed sine of amplitude A peaks at AÂ·N/4, so 4/N turns a bin into an amplitude.
    constexpr float AmplitudeScale = 4.0f / static_cast<float>(FftSize);
    const auto PowerAt = [R, I](const std::uint32_t Bin) { return R[Bin] * R[Bin] + I[Bin] * I[Bin]; };
    for (std::size_t B = 0; B < AudioSpectrum::BandCount; ++B) {
        const BandBins& Map = Bins[B];
        float Magnitude = 0.0f;
        if (Map.Lerp >= 0.0f) {
            Magnitude = std::sqrt(PowerAt(Map.First)) * (1.0f - Map.Lerp) + std::sqrt(PowerAt(Map.Last)) * Map.Lerp;
        } else {
            float Power = 0.0f;
            for (std::uint32_t K = Map.First; K <= Map.Last; ++K) {
                Power = std::max(Power, PowerAt(K));
            }
            Magnitude = std::sqrt(Power);
        }
        const float Db = 20.0f * std::log10(Magnitude * AmplitudeScale + 1e-9f) + Map.TiltDb;
        RawBands[B] = std::clamp((Db - FloorDb) / (CeilDb - FloorDb), 0.0f, 1.0f);
    }

    // Beat: the bass rising well above its recent average, at most every BeatRefractorySeconds.
    float Bass = 0.0f;
    for (std::size_t B = 0; B < BassBands; ++B) {
        Bass += RawBands[B];
    }
    Bass /= static_cast<float>(BassBands);
    SinceBeatSeconds += DeltaSeconds;
    if (Bass - BassAverage > BeatRise && Bass > BeatFloor && SinceBeatSeconds > BeatRefractorySeconds) {
        Current.Beat = 1.0f;
        SinceBeatSeconds = 0.0f;
    } else {
        Current.Beat *= 1.0f - Coefficient(DeltaSeconds, BeatDecaySeconds);
    }
    BassAverage += (Bass - BassAverage) * Coefficient(DeltaSeconds, BassAverageSeconds);

    Smooth(DeltaSeconds, RawRms, RawPeak);
    Current.bLive = true;
    return Current;
}

const AudioSpectrum& SpectrumAnalyzer::Decay(float DeltaSeconds) {
    DeltaSeconds = ClampDelta(DeltaSeconds);
    RawBands.fill(0.0f);
    SinceBeatSeconds += DeltaSeconds;
    Current.Beat *= 1.0f - Coefficient(DeltaSeconds, BeatDecaySeconds);
    BassAverage *= 1.0f - Coefficient(DeltaSeconds, BassAverageSeconds);
    Smooth(DeltaSeconds, 0.0f, 0.0f);
    Current.bLive = false;
    return Current;
}

void SpectrumAnalyzer::Smooth(const float DeltaSeconds, const float RawRms, const float RawPeak) {
    const float Attack = Coefficient(DeltaSeconds, Tuning.AttackSeconds);
    const float Release = Coefficient(DeltaSeconds, Tuning.ReleaseSeconds);
    const auto Ease = [Attack, Release](float& Value, const float Target) { Value += (Target - Value) * (Target > Value ? Attack : Release); };
    for (std::size_t B = 0; B < AudioSpectrum::BandCount; ++B) {
        Ease(Current.Bands[B], RawBands[B]);
    }
    Ease(Current.Rms, RawRms);
    Ease(Current.Peak, std::min(RawPeak, 1.0f));
}

} // namespace unsignedhx
