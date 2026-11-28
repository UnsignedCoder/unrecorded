#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>

#include "tests/common/TestTempDir.h"
#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/RangeFetcher.h"
#include "AacTestFile.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** A fake "server" over an in-memory blob, with switchable expiry. */
    struct FakeServer {
        std::string Blob;
        std::atomic<int> Calls{0};
        std::atomic<bool> bExpireOldUrl{false};

        RangeFetcher::FetchFn Fn() {
            return [this](const std::string& Url, std::uint64_t Start, std::uint64_t End, const std::stop_token&) -> Result<std::string> {
                ++Calls;
                if (bExpireOldUrl && Url == "https://old") {
                    return MakeError(ErrorCode::HttpError, "expired", 403);
                }
                if (Start > End || End >= Blob.size()) {
                    return MakeError(ErrorCode::HttpError, "bad range", 416);
                }
                return Blob.substr(static_cast<std::size_t>(Start), static_cast<std::size_t>(End - Start + 1));
            };
        }
    };

    /** Polls Condition until true or timeout (no fixed sleeps: robust under load). */
    template <typename F>
    bool Eventually(F Condition, std::chrono::milliseconds Timeout = 3s) {
        const auto Deadline = std::chrono::steady_clock::now() + Timeout;
        while (std::chrono::steady_clock::now() < Deadline) {
            if (Condition()) { return true; }
            std::this_thread::sleep_for(5ms);
        }
        return Condition();
    }

    std::string Pattern(std::size_t Size) {
        std::string S(Size, '\0');
        for (std::size_t I = 0; I < Size; ++I) { S[I] = static_cast<char>((I * 131) ^ (I >> 7)); }
        return S;
    }
} // namespace

TEST(RangeFetcher, ReadsAcrossChunkBoundariesExactly) {
    FakeServer Server{Pattern(300'000)};
    RangeFetcher Fetcher("https://new", Server.Blob.size(), Server.Fn(), {.ChunkBytes = 64 * 1024, .ReadAheadChunks = 2});
    std::string Out(100'000, '\0');
    auto Got = Fetcher.ReadAt(60'000, std::as_writable_bytes(std::span(Out)));
    ASSERT_TRUE(Got);
    EXPECT_EQ(*Got, 100'000u);
    EXPECT_EQ(Out, Server.Blob.substr(60'000, 100'000));
    // Tail read clamps at end of file.
    auto Tail = Fetcher.ReadAt(299'990, std::as_writable_bytes(std::span(Out)));
    EXPECT_EQ(*Tail, 10u);
    EXPECT_EQ(*Fetcher.ReadAt(300'000, std::as_writable_bytes(std::span(Out))), 0u);
}

TEST(RangeFetcher, ReadAheadPrefetchesAndBufferedRangesMerge) {
    FakeServer Server{Pattern(1'000'000)};
    RangeFetcher Fetcher("https://new", Server.Blob.size(), Server.Fn(), {.ChunkBytes = 100'000, .ReadAheadChunks = 3});
    std::string One(10, '\0');
    ASSERT_TRUE(Fetcher.ReadAt(0, std::as_writable_bytes(std::span(One))));
    ASSERT_TRUE(Eventually([&] { const auto R = Fetcher.GetBufferedRanges(); return R.size() == 1 && R[0].second >= 400'000u; }));
    const auto Ranges = Fetcher.GetBufferedRanges();
    ASSERT_EQ(Ranges.size(), 1u) << "contiguous chunks merge into one range";
    EXPECT_EQ(Ranges[0].first, 0u);
    EXPECT_GE(Ranges[0].second, 400'000u) << "chunk 0 + 3 read-ahead chunks";
    // A later read inside prefetched data is served correctly. (The request count may still
    // rise: moving the read position lets read-ahead fetch further chunks, which is intended.)
    ASSERT_TRUE(Fetcher.ReadAt(250'000, std::as_writable_bytes(std::span(One))));
    EXPECT_EQ(One, Server.Blob.substr(250'000, 10));
    // No chunk is ever fetched twice.
    ASSERT_TRUE(Eventually([&] { return Fetcher.GetBufferedRanges().at(0).second >= 600'000u; }));
    EXPECT_EQ(Server.Calls.load(), static_cast<int>(Fetcher.GetBufferedRanges().at(0).second / 100'000));
}

TEST(RangeFetcher, ExpiredUrlIsRefreshedOnceAndReadSucceeds) {
    FakeServer Server{Pattern(200'000)};
    Server.bExpireOldUrl = true;
    RangeFetcher Fetcher("https://old", Server.Blob.size(), Server.Fn(), {.ChunkBytes = 64 * 1024, .ReadAheadChunks = 0});
    std::atomic<int> Refreshes{0};
    Fetcher.SetUrlRefresher([&]() -> Result<std::string> { ++Refreshes; return std::string("https://new"); });
    std::string Out(1000, '\0');
    auto Got = Fetcher.ReadAt(70'000, std::as_writable_bytes(std::span(Out)));
    ASSERT_TRUE(Got) << Got.error().ToString();
    EXPECT_EQ(Out, Server.Blob.substr(70'000, 1000));
    EXPECT_GE(Refreshes.load(), 1);
}

TEST(RangeFetcher, ObserverSeesEveryChunkForWriteThroughCaching) {
    FakeServer Server{Pattern(250'000)};
    RangeFetcher Fetcher("https://new", Server.Blob.size(), Server.Fn(), {.ChunkBytes = 100'000, .ReadAheadChunks = 5});
    std::mutex Mutex;
    std::string Reassembled(250'000, '\0');
    std::uint64_t Bytes = 0;
    Fetcher.SetChunkObserver([&](std::uint64_t Offset, const std::string& Chunk) {
        std::scoped_lock Lock(Mutex);
        std::copy(Chunk.begin(), Chunk.end(), Reassembled.begin() + static_cast<std::ptrdiff_t>(Offset));
        Bytes += Chunk.size();
    });
    std::string One(1, '\0');
    ASSERT_TRUE(Fetcher.ReadAt(0, std::as_writable_bytes(std::span(One))));
    ASSERT_TRUE(Eventually([&] { std::scoped_lock Lock(Mutex); return Bytes >= 250'000u; }));
    std::this_thread::sleep_for(50ms); // a duplicate fetch (the bug this guards) would land here
    std::scoped_lock Lock(Mutex);
    EXPECT_EQ(Bytes, 250'000u) << "each chunk must be fetched and observed exactly once";
    EXPECT_EQ(Server.Calls.load(), 3);
    EXPECT_EQ(Reassembled, Server.Blob);
}

TEST(RangeFetcher, DecoderStreamsAacThroughIt) {
    // End-to-end: the MF decoder reads an .m4a through RangeFetcher in small chunks.
    const auto Path = Testing::TestTempDir("ytm-audio-tests") / "stream_src.m4a";
    std::filesystem::create_directories(Path.parent_path());
    ASSERT_TRUE(Testing::WriteSineM4a(Path, 3.0, 440.0, 660.0));
    std::ifstream File(Path, std::ios::binary);
    FakeServer Server{std::string((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>())};
    auto Fetcher = std::make_shared<RangeFetcher>("https://new", Server.Blob.size(), Server.Fn(), RangeFetcher::Options{.ChunkBytes = 16 * 1024});
    auto Decoder = CreateMediaFoundationDecoder(Fetcher);
    ASSERT_TRUE(Decoder) << Decoder.error().ToString();
    std::vector<float> Pcm;
    std::size_t Frames = 0;
    while (true) {
        auto Got = (*Decoder)->DecodeNext(Pcm);
        ASSERT_TRUE(Got);
        if (*Got == 0) { break; }
        Frames += *Got;
    }
    EXPECT_NEAR(static_cast<double>(Frames) / 44100.0, 3.0, 0.06);
    EXPECT_NEAR(Testing::EstimateFrequency(Pcm, 0, 2, 44100.0), 440.0, 5.0);
}
