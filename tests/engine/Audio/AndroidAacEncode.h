#pragma once
// Android only: encodes a stereo 44.1 kHz test tone to raw AAC-LC frames with the platform's AAC
// encoder (AMediaCodec, "audio/mp4a-latm"). Shared by tests/android/AacDecoderDeviceCheck.cpp and
// AacTestFile.h's Android WriteSineM4a, which wraps the frames in an fMP4 file (Mp4TestFile.h).

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <vector>

namespace unsignedhx::Testing {

/** What EncodeSineAac makes. */
struct AacTone {
    /** Raw AAC-LC access units, 1024 frames each, the encoder's priming included. */
    std::vector<std::vector<std::uint8_t>> Frames;
    /** The encoder's AudioSpecificConfig (its codec-config buffer). */
    std::vector<std::uint8_t> Asc;
};

/**
 * @brief Encodes Seconds of a stereo sine (LeftHz left, RightHz right) at 44.1 kHz, 128 kbps.
 * @param bChirpLeft The left channel is a chirp f(t) = LeftHz + 100t instead, which never repeats
 *        (the seek-accuracy tests locate a position by it), like the Windows AacTestFile.h.
 * @param Amplitude Peak of each channel in 16-bit units.
 * @return No frames if the platform has no AAC encoder or it failed.
 */
inline AacTone EncodeSineAac(const double Seconds, const double LeftHz, const double RightHz, const bool bChirpLeft = false, const double Amplitude = 16000.0) {
    constexpr int Rate = 44100;
    AacTone Out;
    AMediaCodec* Codec = AMediaCodec_createEncoderByType("audio/mp4a-latm");
    if (!Codec) {
        return Out;
    }
    AMediaFormat* Format = AMediaFormat_new();
    AMediaFormat_setString(Format, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
    AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_SAMPLE_RATE, Rate);
    AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
    AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_BIT_RATE, 128000);
    AMediaFormat_setInt32(Format, "aac-profile", 2); // AAC-LC
    AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 16384);
    const bool bStarted =
        AMediaCodec_configure(Codec, Format, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK && AMediaCodec_start(Codec) == AMEDIA_OK;
    AMediaFormat_delete(Format);
    if (!bStarted) {
        AMediaCodec_delete(Codec);
        return Out;
    }
    const auto Total = static_cast<std::int64_t>(Seconds * Rate);
    std::int64_t Fed = 0;
    bool bInputDone = false;
    for (int Rounds = 0; Rounds < 200000; ++Rounds) {
        if (!bInputDone) {
            const ssize_t In = AMediaCodec_dequeueInputBuffer(Codec, 1000);
            if (In >= 0) {
                std::size_t Capacity = 0;
                std::uint8_t* Buffer = AMediaCodec_getInputBuffer(Codec, static_cast<std::size_t>(In), &Capacity);
                const std::int64_t Count = std::min<std::int64_t>(Total - Fed, static_cast<std::int64_t>(Capacity / 4));
                for (std::int64_t I = 0; I < Count; ++I) {
                    const double T = static_cast<double>(Fed + I) / Rate;
                    const double LeftPhase = bChirpLeft ? 2 * std::numbers::pi * (LeftHz * T + 50.0 * T * T) : 2 * std::numbers::pi * LeftHz * T;
                    const auto L = static_cast<std::int16_t>(std::lround(Amplitude * std::sin(LeftPhase)));
                    const auto R = static_cast<std::int16_t>(std::lround(Amplitude * std::sin(2 * std::numbers::pi * RightHz * T)));
                    std::memcpy(Buffer + I * 4, &L, 2);
                    std::memcpy(Buffer + I * 4 + 2, &R, 2);
                }
                const auto TimeUs = static_cast<std::uint64_t>(Fed * 1'000'000 / Rate);
                Fed += Count;
                bInputDone = Fed >= Total;
                AMediaCodec_queueInputBuffer(Codec, static_cast<std::size_t>(In), 0, static_cast<std::size_t>(Count * 4), TimeUs,
                                             bInputDone ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
            }
        }
        AMediaCodecBufferInfo Info{};
        const ssize_t OutIndex = AMediaCodec_dequeueOutputBuffer(Codec, &Info, 1000);
        if (OutIndex < 0) {
            continue;
        }
        std::size_t Capacity = 0;
        const std::uint8_t* Buffer = AMediaCodec_getOutputBuffer(Codec, static_cast<std::size_t>(OutIndex), &Capacity);
        if (Info.size > 0 && Buffer) {
            std::vector<std::uint8_t> Bytes(Buffer + Info.offset, Buffer + Info.offset + Info.size);
            if (Info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
                Out.Asc = std::move(Bytes);
            } else {
                Out.Frames.push_back(std::move(Bytes));
            }
        }
        AMediaCodec_releaseOutputBuffer(Codec, static_cast<std::size_t>(OutIndex), false);
        if (Info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
            break;
        }
    }
    AMediaCodec_stop(Codec);
    AMediaCodec_delete(Codec);
    return Out;
}

} // namespace unsignedhx::Testing
