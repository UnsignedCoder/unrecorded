// 14.1.5: the Android AAC decoder fixture run, on an emulator or device (ADR-0256).
//
// A standalone native program (no gtest, no vcpkg): it makes its own AAC fixture with the
// platform's AAC encoder (AMediaCodec), wraps the frames in an fMP4 file with the same builder
// the desktop tests use (tests/engine/Audio/Mp4TestFile.h), then drives CreatePlatformDecoder
// (AndroidAacDecoder: our validation gate, Mp4SampleReader and AMediaCodec) through the checks
// Player relies on: the format, the priming the edit list hides, the tone in each channel,
// sample-accurate seeks, the end of the stream, and malformed input. Exit code = failures.
//
// Build (x86_64 emulator; use aarch64-linux-android30 for arm64) from the repo root:
//   clang++ --target=x86_64-linux-android30 -std=c++23 -O1 -I. -Itests/engine/Audio
//     tests/android/AacDecoderDeviceCheck.cpp engine/Private/Platform/Android/AudioDecoder.cpp
//     engine/Private/Audio/Mp4SampleReader.cpp engine/Private/Audio/Mp4Validator.cpp
//     engine/Private/Core/Result.cpp engine/Private/Core/Logger.cpp engine/Private/Core/LogCategories.cpp
//     engine/Private/Core/SafeFs.cpp engine/Private/Platform/Posix/SafeFs.cpp
//     engine/Private/Platform/Android/LogSink.cpp -lmediandk -llog -static-libstdc++ -o aac-decoder-check
// Run on the emulator only, with an explicit serial (docs/engine/TESTING.md):
//   tools\android\adb-run.ps1 -Serial emulator-NNNN aac-decoder-check

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Mp4SampleReader.h"
#include "Mp4TestFile.h"

using namespace unsignedhx;
using namespace unsignedhx::Testing::Mp4;

namespace {
    constexpr int Rate = 44100;
    constexpr double LeftHz = 440.0;
    constexpr double RightHz = 880.0;
    constexpr double Seconds = 4.0;
    /** The edit list's priming in the fixture (the encoder delay a real file declares). */
    constexpr std::uint32_t Priming = 2048;

    int Failures = 0;

    void Check(const bool bOk, const std::string& What) {
        std::printf("%s %s\n", bOk ? "PASS" : "FAIL", What.c_str());
        Failures += bOk ? 0 : 1;
    }

    /** Encodes a stereo sine (440 Hz left, 880 Hz right) to raw AAC-LC frames with AMediaCodec. */
    std::vector<ByteVec> EncodeSine(ByteVec& Asc) {
        std::vector<ByteVec> Frames;
        AMediaCodec* Codec = AMediaCodec_createEncoderByType("audio/mp4a-latm");
        if (!Codec) {
            return Frames;
        }
        AMediaFormat* Format = AMediaFormat_new();
        AMediaFormat_setString(Format, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
        AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_SAMPLE_RATE, Rate);
        AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
        AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_BIT_RATE, 128000);
        AMediaFormat_setInt32(Format, "aac-profile", 2); // AAC-LC
        AMediaFormat_setInt32(Format, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE, 16384);
        const bool bStarted = AMediaCodec_configure(Codec, Format, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK && AMediaCodec_start(Codec) == AMEDIA_OK;
        AMediaFormat_delete(Format);
        if (!bStarted) {
            AMediaCodec_delete(Codec);
            return Frames;
        }
        const auto Total = static_cast<std::int64_t>(Seconds * Rate);
        std::int64_t Fed = 0;
        bool bInputDone = false;
        for (int Rounds = 0; Rounds < 100000; ++Rounds) {
            if (!bInputDone) {
                const ssize_t In = AMediaCodec_dequeueInputBuffer(Codec, 1000);
                if (In >= 0) {
                    std::size_t Capacity = 0;
                    std::uint8_t* Buffer = AMediaCodec_getInputBuffer(Codec, static_cast<std::size_t>(In), &Capacity);
                    const std::int64_t Count = std::min<std::int64_t>(Total - Fed, static_cast<std::int64_t>(Capacity / 4));
                    for (std::int64_t I = 0; I < Count; ++I) {
                        const double T = static_cast<double>(Fed + I) / Rate;
                        const auto L = static_cast<std::int16_t>(std::lround(12000.0 * std::sin(2 * std::numbers::pi * LeftHz * T)));
                        const auto R = static_cast<std::int16_t>(std::lround(12000.0 * std::sin(2 * std::numbers::pi * RightHz * T)));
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
            const ssize_t Out = AMediaCodec_dequeueOutputBuffer(Codec, &Info, 1000);
            if (Out < 0) {
                continue;
            }
            std::size_t Capacity = 0;
            const std::uint8_t* Buffer = AMediaCodec_getOutputBuffer(Codec, static_cast<std::size_t>(Out), &Capacity);
            if (Info.size > 0 && Buffer) {
                ByteVec Bytes(Buffer + Info.offset, Buffer + Info.offset + Info.size);
                if (Info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
                    Asc = std::move(Bytes);
                } else {
                    Frames.push_back(std::move(Bytes));
                }
            }
            AMediaCodec_releaseOutputBuffer(Codec, static_cast<std::size_t>(Out), false);
            if (Info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
                break;
            }
        }
        AMediaCodec_stop(Codec);
        AMediaCodec_delete(Codec);
        return Frames;
    }

    /** Decodes to the end; nullopt on an error. */
    std::optional<std::vector<float>> DecodeAll(IAudioDecoder& Decoder, std::string& Error) {
        std::vector<float> Pcm;
        for (int Chunks = 0; Chunks < 100000; ++Chunks) {
            Result<std::size_t> Got = Decoder.DecodeNext(Pcm);
            if (!Got) {
                Error = Got.error().ToString();
                return std::nullopt;
            }
            if (*Got == 0) {
                return Pcm;
            }
        }
        Error = "no end of stream";
        return std::nullopt;
    }

    /** Zero crossings per second of one channel over [From, From + Count) frames. */
    double CrossingsPerSecond(const std::vector<float>& Pcm, std::size_t Channel, std::size_t From, std::size_t Count) {
        int Crossings = 0;
        for (std::size_t I = From + 1; I < From + Count && (I * 2 + Channel) < Pcm.size(); ++I) {
            const float A = Pcm[(I - 1) * 2 + Channel];
            const float B = Pcm[I * 2 + Channel];
            Crossings += (A < 0.0f) != (B < 0.0f) ? 1 : 0;
        }
        return Crossings * static_cast<double>(Rate) / static_cast<double>(Count);
    }

    std::unique_ptr<IAudioDecoder> Open(const ByteVec& File, std::string& Error) {
        Result<std::unique_ptr<IAudioDecoder>> Decoder = CreatePlatformDecoder(Memory(File));
        if (!Decoder) {
            Error = Decoder.error().ToString();
            return nullptr;
        }
        return std::move(*Decoder);
    }
} // namespace

int main() {
    ByteVec Asc;
    const std::vector<ByteVec> Frames = EncodeSine(Asc);
    Check(Frames.size() > 150, std::format("the platform AAC encoder made the fixture ({} frames)", Frames.size()));
    if (Frames.empty()) {
        return Failures;
    }
    Spec S;
    S.Frames = Frames;
    S.Fragments = 8;
    S.bWithEdts = true;
    S.EditMediaTime = Priming;
    Check(Asc == AudioSpecificConfig(S), std::format("the encoder's AudioSpecificConfig matches the fixture's ({} bytes)", Asc.size()));
    const ByteVec File = MakeFragmented(S);
    const std::size_t MediaFrames = Frames.size() * 1024;
    const std::size_t Playable = MediaFrames - Priming;

    // Format, duration, the whole stream.
    std::string Error;
    std::unique_ptr<IAudioDecoder> Decoder = Open(File, Error);
    Check(Decoder != nullptr, "CreatePlatformDecoder opens the fixture " + Error);
    if (!Decoder) {
        return Failures;
    }
    Check(Decoder->GetFormat().SampleRate == Rate && Decoder->GetFormat().Channels == 2,
          std::format("format {} Hz, {} ch", Decoder->GetFormat().SampleRate, Decoder->GetFormat().Channels));
    const auto ExpectedMs = static_cast<long long>(Playable * 1000 / Rate);
    Check(std::abs(Decoder->GetDuration().count() - ExpectedMs) <= 1, std::format("duration {} ms (expected {} ms)", Decoder->GetDuration().count(), ExpectedMs));
    const std::optional<std::vector<float>> Whole = DecodeAll(*Decoder, Error);
    Check(Whole.has_value(), "decodes to the end " + Error);
    if (!Whole) {
        return Failures;
    }
    const std::size_t Decoded = Whole->size() / 2;
    Check(Decoded + 1024 >= Playable && Decoded <= Playable, std::format("{} frames decoded, {} in the file after {} of priming", Decoded, Playable, Priming));
    const double Left = CrossingsPerSecond(*Whole, 0, Rate, Rate);
    const double Right = CrossingsPerSecond(*Whole, 1, Rate, Rate);
    Check(std::abs(Left - 2 * LeftHz) < 2 * LeftHz * 0.02, std::format("left channel is {:.1f} Hz", Left / 2));
    Check(std::abs(Right - 2 * RightHz) < 2 * RightHz * 0.02, std::format("right channel is {:.1f} Hz", Right / 2));
    float Peak = 0.0f;
    for (std::size_t I = Rate * 2; I < Rate * 4 && I < Whole->size(); ++I) {
        Peak = std::max(Peak, std::abs((*Whole)[I]));
    }
    Check(Peak > 0.25f && Peak < 0.6f, std::format("level: peak {:.3f} (12000 / 32768 = 0.366 encoded)", Peak));
    std::vector<float> Extra;
    Result<std::size_t> After = Decoder->DecodeNext(Extra);
    Check(After && *After == 0, "DecodeNext keeps returning 0 after the end");

    // Seeks: sample-accurate against the straight decode (AAC frames overlap, so allow a
    // small difference from the codec state the pre-roll rebuilds).
    for (const long long TargetMs : {0LL, 1000LL, 1777LL, 2500LL, 50LL}) {
        Result<std::chrono::milliseconds> Landed = Decoder->Seek(std::chrono::milliseconds{TargetMs});
        if (!Landed) {
            Check(false, std::format("seek to {} ms: {}", TargetMs, Landed.error().ToString()));
            continue;
        }
        std::vector<float> Chunk;
        while (Chunk.size() < 4096 * 2) {
            Result<std::size_t> Got = Decoder->DecodeNext(Chunk);
            if (!Got || *Got == 0) {
                break;
            }
        }
        const auto Start = static_cast<std::size_t>((TargetMs * Rate + 500) / 1000); // rounded, as MfDecoder
        float MaxDiff = 0.0f;
        const std::size_t Compare = std::min<std::size_t>(4096 * 2, std::min(Chunk.size(), Whole->size() - Start * 2));
        for (std::size_t I = 0; I < Compare; ++I) {
            MaxDiff = std::max(MaxDiff, std::abs(Chunk[I] - (*Whole)[Start * 2 + I]));
        }
        Check(Landed->count() == TargetMs && Compare == 4096 * 2 && MaxDiff < 0.01f,
              std::format("seek to {} ms lands at {} ms, matches the straight decode within {:.5f}", TargetMs, Landed->count(), MaxDiff));
    }
    Result<std::chrono::milliseconds> Past = Decoder->Seek(std::chrono::milliseconds{60'000});
    std::vector<float> Tail;
    Result<std::size_t> TailGot = Past ? Decoder->DecodeNext(Tail) : Result<std::size_t>{std::unexpected(Past.error())};
    Check(TailGot && *TailGot == 0, "a seek past the end is the end of the stream");

    // Malformed input: refused or decoded, never a crash or a hang.
    {
        const ByteVec Cut(File.begin(), File.begin() + static_cast<std::ptrdiff_t>(File.size() / 2));
        std::unique_ptr<IAudioDecoder> Bad = Open(Cut, Error);
        Check(Bad == nullptr, "a truncated file is refused: " + Error);
    }
    {
        Spec Garbage = S;
        for (std::size_t I = 0; I < Garbage.Frames.size(); ++I) {
            for (std::size_t J = 0; J < Garbage.Frames[I].size(); ++J) {
                Garbage.Frames[I][J] = static_cast<std::uint8_t>((I * 2654435761u + J * 40503u) >> 7);
            }
        }
        std::unique_ptr<IAudioDecoder> Noise = Open(MakeFragmented(Garbage), Error);
        std::string NoiseError;
        const bool bEnded = !Noise || DecodeAll(*Noise, NoiseError).has_value() || !NoiseError.empty();
        Check(bEnded, "garbage AAC frames end in an error or the end of the stream, not a hang: " + (Noise ? NoiseError : Error));
    }
    {
        Spec Mono = S;
        Mono.ChannelConfig = 1; // the ASC says mono, the frames are stereo
        Mono.EntryChannels = 1;
        std::unique_ptr<IAudioDecoder> Wrong = Open(MakeFragmented(Mono), Error);
        std::string WrongError;
        if (Wrong) {
            DecodeAll(*Wrong, WrongError);
        }
        Check(true, "frames that contradict their AudioSpecificConfig don't crash: " + (Wrong ? (WrongError.empty() ? "decoded" : WrongError) : Error));
    }

    std::printf("%s: %d failure(s)\n", Failures == 0 ? "OK" : "FAILED", Failures);
    return Failures;
}
