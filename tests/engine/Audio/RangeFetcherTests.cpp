#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <future>
#include <map>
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

TEST(RangeFetcher, ReadAheadWaitsForTheFirstRead) {
    // The read-ahead thread used to start at chunk 0 in the constructor, before the owner could
    // set the chunk observer (or the URL refresher): a chunk fetched in that gap never reached the
    // write-through cache. That was the flake in ObserverSeesEveryChunkForWriteThroughCaching.
    FakeServer Server{Pattern(250'000)};
    RangeFetcher Fetcher("https://new", Server.Blob.size(), Server.Fn(), {.ChunkBytes = 100'000, .ReadAheadChunks = 5});
    std::this_thread::sleep_for(100ms); // the old thread fetched chunk 0 well within this
    EXPECT_EQ(Server.Calls.load(), 0) << "no request before the first ReadAt";
    EXPECT_TRUE(Fetcher.GetBufferedRanges().empty());
    std::string One(1, '\0');
    ASSERT_TRUE(Fetcher.ReadAt(0, std::as_writable_bytes(std::span(One))));
    EXPECT_TRUE(Eventually([&] { return Server.Calls.load() == 3; })) << "then read-ahead fetches the rest";
}

namespace unsignedhx {
    /** Reaches RangeFetcher::EnsureChunk with a stop token the test controls. */
    struct RangeFetcherTestAccess {
        static Result<void> EnsureChunk(RangeFetcher& F, const std::uint64_t Index, const std::stop_token& Token) { return F.EnsureChunk(Index, Token); }
    };
} // namespace unsignedhx

TEST(RangeFetcher, AStoppedWaiterLeavesTheChunkToTheThreadFetchingIt) {
    // ADR-0235: EnsureChunk ignored what the stoppable wait returned. A waiter stopped while
    // another thread fetched the chunk went on to fetch it too and then erased the owner's
    // in-flight mark, so a third reader fetched it a third time.
    constexpr std::uint64_t Chunk = 16 * 1024; // the smallest chunk RangeFetcher allows
    const std::string Blob = Pattern(8 * Chunk);
    std::mutex M;
    std::map<std::uint64_t, int> Calls;
    std::promise<void> Entered;
    std::promise<void> Release;
    std::shared_future<void> Released = Release.get_future().share();
    RangeFetcher::FetchFn Fn = [&](const std::string&, const std::uint64_t Start, const std::uint64_t End, const std::stop_token& Token) -> Result<std::string> {
        int Call = 0;
        {
            std::scoped_lock Lock(M);
            Call = ++Calls[Start];
        }
        if (Start == 5 * Chunk && Call == 1) {
            Entered.set_value();
            Released.wait(); // the owner's request is slow
        }
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "stopped"); // as HttpClient does
        }
        return Blob.substr(static_cast<std::size_t>(Start), static_cast<std::size_t>(End - Start + 1));
    };
    RangeFetcher Fetcher("https://new", Blob.size(), Fn, {.ChunkBytes = Chunk, .ReadAheadChunks = 0});

    std::string Out(10, '\0');
    std::thread Owner([&] { EXPECT_TRUE(Fetcher.ReadAt(5 * Chunk, std::as_writable_bytes(std::span(Out)))); });
    bool bReleased = false;
    // However the test ends, the owner's request finishes and its thread is joined.
    const auto Finish = [&] {
        if (!bReleased) {
            bReleased = true;
            Release.set_value();
        }
        if (Owner.joinable()) {
            Owner.join();
        }
    };
    struct Guard {
        decltype(Finish)& F;
        ~Guard() { F(); }
    } Finally{Finish};
    ASSERT_EQ(Entered.get_future().wait_for(5s), std::future_status::ready) << "chunk 5 was never requested";

    std::stop_source Stop;
    std::future<Result<void>> Stopped = std::async(std::launch::async, [&] { return RangeFetcherTestAccess::EnsureChunk(Fetcher, 5, Stop.get_token()); });
    std::this_thread::sleep_for(100ms); // let it wait on the owner
    Stop.request_stop();
    ASSERT_EQ(Stopped.wait_for(5s), std::future_status::ready);
    const Result<void> StoppedResult = Stopped.get();
    ASSERT_FALSE(StoppedResult) << "a stopped waiter must not report the chunk as ready";
    EXPECT_EQ(StoppedResult.error().Code, ErrorCode::Cancelled);

    // A later reader still finds the chunk in flight and waits for the owner instead of fetching.
    std::future<Result<void>> Third = std::async(std::launch::async, [&] { return RangeFetcherTestAccess::EnsureChunk(Fetcher, 5, {}); });
    std::this_thread::sleep_for(100ms);
    Finish();
    ASSERT_EQ(Third.wait_for(5s), std::future_status::ready);
    EXPECT_TRUE(Third.get());
    EXPECT_EQ(Out, Blob.substr(5 * Chunk, 10));
    std::scoped_lock Lock(M);
    EXPECT_EQ(Calls[5 * Chunk], 1) << "chunk 5 must be requested exactly once";
}

TEST(RangeFetcher, DecoderStreamsAacThroughIt) {
    // End-to-end: the MF decoder reads an .m4a through RangeFetcher in small chunks.
    const auto Path = Testing::TestTempDir("ytm-audio-tests") / "stream_src.m4a";
    std::filesystem::create_directories(Path.parent_path());
    ASSERT_TRUE(Testing::WriteSineM4a(Path, 3.0, 440.0, 660.0));
    std::ifstream File(Path, std::ios::binary);
    FakeServer Server{std::string((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>())};
    auto Fetcher = std::make_shared<RangeFetcher>("https://new", Server.Blob.size(), Server.Fn(), RangeFetcher::Options{.ChunkBytes = 16 * 1024});
    auto Decoder = CreatePlatformDecoder(Fetcher);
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
