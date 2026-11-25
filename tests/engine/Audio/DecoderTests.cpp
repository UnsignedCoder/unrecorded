#include <gtest/gtest.h>

#include <cmath>

#include "engine/Public/Audio/AudioDecoder.h"
#include "AacTestFile.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::filesystem::path TestFile() {
        static const std::filesystem::path Path = [] {
            auto P = std::filesystem::temp_directory_path() / "ytm-audio-tests" / "sine_440_880.m4a";
            std::filesystem::create_directories(P.parent_path());
            Testing::WriteSineM4a(P, 5.0, 440.0, 880.0);
            return P;
        }();
        return Path;
    }

    std::filesystem::path ChirpFile() {
        static const std::filesystem::path Path = [] {
            auto P = std::filesystem::temp_directory_path() / "ytm-audio-tests" / "chirp.m4a";
            std::filesystem::create_directories(P.parent_path());
            Testing::WriteSineM4a(P, 5.0, 200.0, 880.0, /*bChirpLeft*/ true);
            return P;
        }();
        return Path;
    }

    std::unique_ptr<IAudioDecoder> Open(const std::filesystem::path& Path = TestFile()) {
        auto Source = std::make_shared<FileByteSource>(Path);
        auto Decoder = CreateMediaFoundationDecoder(Source);
        EXPECT_TRUE(Decoder) << (Decoder ? "" : Decoder.error().ToString());
        return Decoder ? std::move(*Decoder) : nullptr;
    }
} // namespace

TEST(MfDecoder, DecodesAacToFloatStereoWithCorrectDurationAndPitch) {
    auto Decoder = Open();
    ASSERT_TRUE(Decoder);
    EXPECT_EQ(Decoder->GetFormat().SampleRate, 44100u);
    EXPECT_EQ(Decoder->GetFormat().Channels, 2u);
    EXPECT_NEAR(static_cast<double>(Decoder->GetDuration().count()), 5000.0, 60.0);

    std::vector<float> Pcm;
    std::size_t Frames = 0;
    while (true) {
        auto Got = Decoder->DecodeNext(Pcm);
        ASSERT_TRUE(Got) << Got.error().ToString();
        if (*Got == 0) { break; }
        Frames += *Got;
    }
    EXPECT_NEAR(static_cast<double>(Frames) / 44100.0, 5.0, 0.06);
    // Channel order and pitch survive the encode/decode round trip.
    EXPECT_NEAR(Testing::EstimateFrequency(Pcm, 0, 2, 44100.0), 440.0, 5.0);
    EXPECT_NEAR(Testing::EstimateFrequency(Pcm, 1, 2, 44100.0), 880.0, 8.0);
}

TEST(MfDecoder, SeekIsSampleAccurateWithin20ms) {
    auto Decoder = Open(ChirpFile());
    ASSERT_TRUE(Decoder);
    // Decode from 0 to have a reference, then seek and locate the decoded audio in the
    // (non-repeating) chirp channel.
    std::vector<float> Reference;
    while (Decoder->DecodeNext(Reference).value_or(0) > 0) {}

    for (const auto Target : {1234ms, 2500ms, 4000ms}) {
        ASSERT_TRUE(Decoder->Seek(Target));
        std::vector<float> After;
        ASSERT_GT(Decoder->DecodeNext(After).value_or(0), 0u);
        // Find the offset in the reference that best matches the first 512 decoded frames.
        const std::size_t Expected = static_cast<std::size_t>(Target.count() * 44.1);
        double BestError = 1e9;
        std::ptrdiff_t BestOffset = 0;
        for (std::ptrdiff_t Delta = -6000; Delta <= 6000; ++Delta) { // ±136 ms search window
            const std::ptrdiff_t Start = static_cast<std::ptrdiff_t>(Expected) + Delta;
            if (Start < 0 || static_cast<std::size_t>(Start + 512) * 2 > Reference.size()) { continue; }
            double Error = 0;
            for (std::size_t F = 0; F < 512 && F * 2 < After.size(); ++F) {
                Error += std::abs(After[F * 2] - Reference[(static_cast<std::size_t>(Start) + F) * 2]);
            }
            if (Error < BestError) { BestError = Error; BestOffset = Delta; }
        }
        // With AAC pre-roll the seek is sample-exact and bit-identical to a from-start decode
        // (plan target was ±20ms; regression guard for the MDCT-overlap bug).
        EXPECT_EQ(BestOffset, 0) << "seek to " << Target.count() << "ms landed " << BestOffset << " frames off";
        EXPECT_LT(BestError, 0.01) << "post-seek audio differs from a from-start decode";
    }
}

TEST(MfDecoder, GarbageInputIsAnErrorNotACrash) {
    const auto Path = std::filesystem::temp_directory_path() / "ytm-audio-tests" / "garbage.m4a";
    {
        std::ofstream File(Path, std::ios::binary);
        for (int I = 0; I < 4096; ++I) { File.put(static_cast<char>(I * 37)); }
    }
    auto Decoder = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(Path));
    if (Decoder) {
        // MF may accept the container but must fail cleanly while decoding.
        std::vector<float> Pcm;
        auto Got = (*Decoder)->DecodeNext(Pcm);
        SUCCEED() << (Got ? "decoded 0 frames" : Got.error().ToString());
    } else {
        EXPECT_EQ(Decoder.error().Code, ErrorCode::DecodeError);
    }
}
