#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "engine/Public/Stream/StreamSource.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    ResolvedStream MakeStream(const std::string& Url, std::int64_t Expire, int Itag = 140, std::uint64_t Length = 4096) {
        return ResolvedStream{.Url = Url, .Itag = Itag, .MimeType = "audio/mp4", .ContentLength = Length, .ExpiresAtUnix = Expire};
    }
} // namespace

TEST(StreamUrlLifecycle, RefreshesProactivelyBeforeExpiry) {
    std::int64_t Now = 1000;
    int Calls = 0;
    StreamUrlLifecycle L(
        MakeStream("u1", 2000), [&] { ++Calls; return Result<ResolvedStream>(MakeStream("u" + std::to_string(Calls + 1), Now + 21600)); }, 300s,
        [&] { return Now; });
    EXPECT_EQ(*L.CurrentUrl(), "u1"); // 1000 s left > 300 s margin
    Now = 1650;
    EXPECT_EQ(*L.CurrentUrl(), "u1");
    Now = 1701; // inside the margin
    EXPECT_EQ(*L.CurrentUrl(), "u2");
    EXPECT_EQ(*L.CurrentUrl(), "u2"); // fresh URL is good for hours: no second resolve
    EXPECT_EQ(Calls, 1);
    EXPECT_EQ(L.GetRefreshCount(), 1);
}

TEST(StreamUrlLifecycle, KeepsOldUrlWhenProactiveRefreshFailsAndRejectsFormatChanges) {
    StreamUrlLifecycle Failing(MakeStream("u1", 1100), [] { return Result<ResolvedStream>(MakeError(ErrorCode::NetworkUnavailable, "offline")); }, 300s,
                               [] { return std::int64_t{1000}; });
    EXPECT_EQ(*Failing.CurrentUrl(), "u1");
    EXPECT_EQ(Failing.ForceRefresh().error().Code, ErrorCode::NetworkUnavailable);

    StreamUrlLifecycle Changed(MakeStream("u1", 0), [] { return Result<ResolvedStream>(MakeStream("u2", 0, 141, 9999)); }, 300s);
    EXPECT_EQ(*Changed.CurrentUrl(), "u1"); // expire unknown: no proactive refresh
    EXPECT_EQ(Changed.ForceRefresh().error().Code, ErrorCode::InvalidState);
    EXPECT_EQ(*Changed.CurrentUrl(), "u1");
}

// 3.5.4: the server rejects the old URL mid-stream; the fetcher re-resolves through the
// lifecycle and gets the same byte range from the new URL.
TEST(StreamUrlLifecycle, RangeFetcherResumesAtTheSameOffsetAfter403) {
    auto L = std::make_shared<StreamUrlLifecycle>(MakeStream("old", 0, 140, 65536), [] { return Result<ResolvedStream>(MakeStream("new", 0, 140, 65536)); },
                                                  300s);
    std::vector<std::pair<std::string, std::uint64_t>> Requests;
    std::mutex Mutex;
    RangeFetcher::FetchFn Fetch = [&, L](const std::string&, std::uint64_t Start, std::uint64_t End, const std::stop_token&) -> Result<std::string> {
        const std::string Url = *L->CurrentUrl();
        {
            std::scoped_lock Lock(Mutex);
            Requests.emplace_back(Url, Start);
        }
        if (Url == "old" && Start >= 32768) {
            return MakeError(ErrorCode::HttpError, "expired", 403);
        }
        return std::string(End - Start + 1, static_cast<char>('a' + Start / 16384));
    };
    RangeFetcher Fetcher("old", 65536, Fetch, RangeFetcher::Options{.ChunkBytes = 16384, .ReadAheadChunks = 0, .KeepBehindChunks = 8});
    Fetcher.SetUrlRefresher([L] { return L->ForceRefresh(); });

    std::vector<std::byte> Buf(16384);
    for (std::uint64_t Offset = 0; Offset < 65536; Offset += 16384) {
        auto Read = Fetcher.ReadAt(Offset, Buf);
        ASSERT_TRUE(Read) << Offset << ": " << Read.error().ToString();
        ASSERT_EQ(*Read, 16384u);
        EXPECT_EQ(static_cast<char>(Buf[0]), static_cast<char>('a' + Offset / 16384));
    }
    EXPECT_EQ(L->GetRefreshCount(), 1);
    std::scoped_lock Lock(Mutex);
    // old@0, old@16K, old@32K (403), new@32K (retry of the same range), new@48K
    ASSERT_GE(Requests.size(), 5u);
    EXPECT_EQ(Requests[2], std::make_pair(std::string("old"), std::uint64_t{32768}));
    EXPECT_EQ(Requests[3], std::make_pair(std::string("new"), std::uint64_t{32768}));
}

// The whole native path against YouTube: resolve -> ranged fetch -> Media Foundation
// decode -> player (null output), including a seek.
TEST(StreamSource, LIVE_PlaysAResolvedTrackAndSeeks) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, std::filesystem::temp_directory_path() / "ytm-resolver-context.json", std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    const auto BoxDir = JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    JsSandbox Box(BoxDir / "ytm-jsbox.exe");
    const auto Cache = std::filesystem::temp_directory_path() / "ytm-resolver-cache";
    CipherSolver Solver(Box, BoxDir / "ejs", Cache);
    StreamResolver Resolver(Http, Client, Solver, Cache);

    const auto Started = std::chrono::steady_clock::now();
    auto Opened = OpenStream(Resolver, Http, "dQw4w9WgXcQ");
    ASSERT_TRUE(Opened) << Opened.error().ToString();
    auto Decoder = CreateMediaFoundationDecoder(Opened->Source);
    ASSERT_TRUE(Decoder) << Decoder.error().ToString();
    EXPECT_GT((*Decoder)->GetDuration().count(), 200'000);

    Player P(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(P.Load(std::move(*Decoder)));
    P.Play();
    const auto Deadline = std::chrono::steady_clock::now() + 15s;
    while (P.GetState() != PlayerState::Playing && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_EQ(P.GetState(), PlayerState::Playing) << PlayerStateName(P.GetState());
    const auto TimeToAudio = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Started);
    std::this_thread::sleep_for(1500ms);
    EXPECT_GT(P.GetPosition().count(), 1000);

    // Signed out, googlevideo serves only about the first minute (ADR-0017): seek inside it.
    P.Seek(40'000ms);
    std::this_thread::sleep_for(3s);
    EXPECT_EQ(P.GetState(), PlayerState::Playing) << PlayerStateName(P.GetState());
    EXPECT_GT(P.GetPosition().count(), 40'000);
    EXPECT_LT(P.GetPosition().count(), 45'000);
    std::printf("time to first audio %lld ms, %llu range requests, position after seek %lld ms\n", static_cast<long long>(TimeToAudio.count()),
                static_cast<unsigned long long>(Opened->Source->GetRequestCount()), static_cast<long long>(P.GetPosition().count()));
    P.Stop();
}
