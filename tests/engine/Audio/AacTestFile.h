#pragma once
// Generates a stereo 44.1 kHz AAC .m4a containing a pure sine tone, using Windows' built-in
// Media Foundation AAC encoder, or on Android the platform AAC encoder (AMediaCodec) with the
// frames wrapped in a YouTube-shaped fMP4 (Mp4TestFile.h; 14.1.9). Tests use it instead of
// committed binary fixtures.

#if defined(_WIN32)
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#elif defined(__ANDROID__)
#include <fstream>

#include "AndroidAacEncode.h"
#include "Mp4TestFile.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <numbers>
#include <vector>

namespace unsignedhx::Testing {

#if defined(__ANDROID__)
/**
 * @return true on success. LeftHz/RightHz let tests check channel order. The file has an edit
 *         list hiding the encoder's 2048 frames of priming, like a YouTube stream, and a fragment
 *         about every second with a sidx.
 */
inline bool WriteSineM4a(const std::filesystem::path& Path, const double Seconds, const double LeftHz, const double RightHz,
                         const bool bChirpLeft = false) {
    AacTone Tone = EncodeSineAac(Seconds, LeftHz, RightHz, bChirpLeft);
    if (Tone.Frames.empty()) {
        return false;
    }
    Mp4::Spec S;
    S.Fragments = static_cast<int>(std::max<std::size_t>(1, (Tone.Frames.size() + 42) / 43));
    S.Frames = std::move(Tone.Frames);
    S.bWithEdts = true;
    S.EditMediaTime = 2048;
    const Mp4::ByteVec File = Mp4::MakeFragmented(S);
    std::error_code Ec;
    std::filesystem::remove(Path, Ec);
    std::ofstream Out(Path, std::ios::binary);
    Out.write(reinterpret_cast<const char*>(File.data()), static_cast<std::streamsize>(File.size()));
    return static_cast<bool>(Out);
}
#elif defined(_WIN32)
/** @return true on success. LeftHz/RightHz let tests check channel order. */
inline bool WriteSineM4a(const std::filesystem::path& Path, const double Seconds, const double LeftHz, const double RightHz,
                         const bool bChirpLeft = false) {
    using Microsoft::WRL::ComPtr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        return false;
    }
    constexpr UINT32 Rate = 44100;
    constexpr UINT32 Channels = 2;

    std::filesystem::remove(Path);
    ComPtr<IMFSinkWriter> Writer;
    if (FAILED(MFCreateSinkWriterFromURL(Path.c_str(), nullptr, nullptr, &Writer))) {
        return false;
    }
    ComPtr<IMFMediaType> OutType;
    MFCreateMediaType(&OutType);
    OutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    OutType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    OutType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    OutType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, Rate);
    OutType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, Channels);
    OutType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000); // 128 kbps, like itag 140
    DWORD Stream = 0;
    if (FAILED(Writer->AddStream(OutType.Get(), &Stream))) {
        return false;
    }
    ComPtr<IMFMediaType> InType;
    MFCreateMediaType(&InType);
    InType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    InType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    InType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    InType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, Rate);
    InType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, Channels);
    InType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, Channels * 2);
    InType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, Rate * Channels * 2);
    if (FAILED(Writer->SetInputMediaType(Stream, InType.Get(), nullptr)) || FAILED(Writer->BeginWriting())) {
        return false;
    }

    const auto TotalFrames = static_cast<std::uint64_t>(Seconds * Rate);
    constexpr std::uint64_t ChunkFrames = Rate / 10; // 100 ms
    for (std::uint64_t Start = 0; Start < TotalFrames; Start += ChunkFrames) {
        const std::uint64_t Frames = std::min(ChunkFrames, TotalFrames - Start);
        ComPtr<IMFMediaBuffer> Buffer;
        MFCreateMemoryBuffer(static_cast<DWORD>(Frames * Channels * 2), &Buffer);
        BYTE* Data = nullptr;
        Buffer->Lock(&Data, nullptr, nullptr);
        auto* Pcm = reinterpret_cast<std::int16_t*>(Data);
        for (std::uint64_t F = 0; F < Frames; ++F) {
            const double T = static_cast<double>(Start + F) / Rate;
            // Chirp: f(t) = LeftHz + 100t, phase = 2π(LeftHz·t + 50t²). Never repeats, so any
            // position in the stream can be located exactly (for seek-accuracy tests).
            const double LeftPhase = bChirpLeft ? 2 * std::numbers::pi * (LeftHz * T + 50.0 * T * T) : 2 * std::numbers::pi * LeftHz * T;
            Pcm[F * 2 + 0] = static_cast<std::int16_t>(16000 * std::sin(LeftPhase));
            Pcm[F * 2 + 1] = static_cast<std::int16_t>(16000 * std::sin(2 * std::numbers::pi * RightHz * T));
        }
        Buffer->Unlock();
        Buffer->SetCurrentLength(static_cast<DWORD>(Frames * Channels * 2));
        ComPtr<IMFSample> Sample;
        MFCreateSample(&Sample);
        Sample->AddBuffer(Buffer.Get());
        Sample->SetSampleTime(static_cast<LONGLONG>(Start * 10'000'000 / Rate));
        Sample->SetSampleDuration(static_cast<LONGLONG>(Frames * 10'000'000 / Rate));
        if (FAILED(Writer->WriteSample(Stream, Sample.Get()))) {
            return false;
        }
    }
    return SUCCEEDED(Writer->Finalize());
}
#endif

/** Estimates a mono channel's frequency from zero crossings. */
inline double EstimateFrequency(const std::vector<float>& Interleaved, const std::size_t Channel, const std::size_t Channels, const double Rate) {
    std::size_t Crossings = 0;
    const std::size_t Frames = Interleaved.size() / Channels;
    for (std::size_t F = 1; F < Frames; ++F) {
        const float A = Interleaved[(F - 1) * Channels + Channel];
        const float B = Interleaved[F * Channels + Channel];
        if ((A < 0.0f && B >= 0.0f) || (A >= 0.0f && B < 0.0f)) {
            ++Crossings;
        }
    }
    return (static_cast<double>(Crossings) / 2.0) / (static_cast<double>(Frames) / Rate);
}

} // namespace unsignedhx::Testing
