// 14.1.5: the Android AAC decoder fixture run, on an emulator or device (ADR-0256).
//
// A standalone native program (no gtest): it makes its own AAC fixture with the platform's AAC
// encoder (AMediaCodec, tests/engine/Audio/AndroidAacEncode.h), wraps the frames in an fMP4 file with the same builder
// the desktop tests use (tests/engine/Audio/Mp4TestFile.h), then drives CreatePlatformDecoder
// (AndroidAacDecoder: our validation gate, Mp4SampleReader and AMediaCodec) through the checks
// Player relies on: the format, the priming the edit list hides, the tone in each channel,
// sample-accurate seeks, the end of the stream, and malformed input. Exit code = failures.
//
// Built by the android-x64-debug preset as ytm_aac_decoder_check (tests/CMakeLists.txt, 14.1.9)
// and run by ctest as android_aac_decoder_check on the emulator. By hand, on the emulator only,
// with an explicit serial (docs/TESTING.md):
//   tools\android\adb-run.ps1 -Serial emulator-NNNN <build>\tests\ytm_aac_decoder_check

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
#include "AndroidAacEncode.h"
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
        Testing::AacTone Tone = Testing::EncodeSineAac(Seconds, LeftHz, RightHz, false, 12000.0);
        Asc = std::move(Tone.Asc);
        return std::move(Tone.Frames);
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
    const auto DecodeStart = std::chrono::steady_clock::now();
    const std::optional<std::vector<float>> Whole = DecodeAll(*Decoder, Error);
    const auto DecodeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - DecodeStart).count();
    Check(Whole.has_value(), "decodes to the end " + Error);
    if (!Whole) {
        return Failures;
    }
    const std::size_t Decoded = Whole->size() / 2;
    // Information only: the Player needs well over 1x real time to keep its ring full.
    std::printf("INFO decoded %.0f ms of audio in %.0f ms (%.1fx real time)\n", Decoded * 1000.0 / Rate, DecodeMs,
                DecodeMs > 0.0 ? Decoded * 1000.0 / Rate / DecodeMs : 0.0);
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
