#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Net/NetworkPolicy.h"
#include "tests/common/FakeDownloadSource.h"
#include "tests/common/SecretStorage.h"
#include "tests/common/TestTempDir.h"
#include "tests/engine/Api/FakeAndroidHost.h"

// The network policy (Engine API v22, ROADMAP 14.7.1, ADR-0342 / ADR-0343): the decision table,
// the monitor's conditions callback, the download queue's hold, and the engine following the
// fake platform host's network kind and Data Saver.

using namespace unsignedhx;
using namespace std::chrono_literals;
using unsignedhx::test::FakeAndroidHost;

namespace {
    EngineOptions Headless() {
        return EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false};
    }
    template <typename P>
    bool WaitUntil(P Predicate, std::chrono::milliseconds Limit) {
        const auto Deadline = std::chrono::steady_clock::now() + Limit;
        while (!Predicate() && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(10ms);
        }
        return Predicate();
    }
    NetworkPolicyDecision Decide(const NetworkPolicySettings& S, const NetworkKind Kind, const bool bDataSaver = false) {
        return DecideNetworkPolicy(S, NetworkConditions{.Kind = Kind, .bDataSaver = bDataSaver});
    }
} // namespace

TEST(NetworkPolicy, DefaultsFollowMobileUx) {
    const NetworkPolicySettings Defaults;
    // Wi-Fi: best quality, prefetch, downloads.
    NetworkPolicyDecision D = Decide(Defaults, NetworkKind::Unmetered);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Auto);
    EXPECT_TRUE(D.bPrefetch);
    EXPECT_TRUE(D.bDownloads);
    EXPECT_EQ(D.DownloadQuality, AudioQuality::Auto) << "no download quality set: Auto, as the desktop always did";
    // Mobile data: Normal, no prefetch, downloads wait for Wi-Fi.
    D = Decide(Defaults, NetworkKind::Metered);
    EXPECT_EQ(D.Kind, NetworkKind::Metered);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Normal);
    EXPECT_FALSE(D.bPrefetch);
    EXPECT_FALSE(D.bDownloads);
    // Offline: nothing fetches.
    D = Decide(Defaults, NetworkKind::Offline);
    EXPECT_FALSE(D.bPrefetch);
    EXPECT_FALSE(D.bDownloads);
}

TEST(NetworkPolicy, UserChoicesPerNetwork) {
    const NetworkPolicySettings S{.UnmeteredQuality = AudioQuality::Low,
                                  .MeteredQuality = AudioQuality::High,
                                  .bMeteredPrefetch = true,
                                  .bDownloadsUnmeteredOnly = false,
                                  .DownloadQuality = AudioQuality::High};
    NetworkPolicyDecision D = Decide(S, NetworkKind::Unmetered);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Low);
    EXPECT_EQ(D.DownloadQuality, AudioQuality::High);
    D = Decide(S, NetworkKind::Metered);
    EXPECT_EQ(D.StreamQuality, AudioQuality::High);
    EXPECT_TRUE(D.bPrefetch);
    EXPECT_TRUE(D.bDownloads);
    EXPECT_EQ(D.DownloadQuality, AudioQuality::High);
}

TEST(NetworkPolicy, DataSaverCapsAutoAndStopsPrefetchOnMobileDataOnly) {
    NetworkPolicySettings S{.MeteredQuality = AudioQuality::Auto, .bMeteredPrefetch = true, .bDownloadsUnmeteredOnly = false};
    NetworkPolicyDecision D = Decide(S, NetworkKind::Metered, true);
    EXPECT_TRUE(D.bDataSaver);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Normal) << "Auto is no override: capped at Normal";
    EXPECT_FALSE(D.bPrefetch) << "no background fetching under Data Saver";
    EXPECT_TRUE(D.bDownloads) << "downloads follow the user's mobile-data switch";
    EXPECT_FALSE(D.bBackgroundSync) << "no library sync on its own either (v24)";
    S.MeteredQuality = AudioQuality::High;
    EXPECT_EQ(Decide(S, NetworkKind::Metered, true).StreamQuality, AudioQuality::High) << "an explicit High is the user's override";
    S.MeteredQuality = AudioQuality::Low;
    EXPECT_EQ(Decide(S, NetworkKind::Metered, true).StreamQuality, AudioQuality::Low);
    // Data Saver doesn't restrict unmetered networks.
    D = Decide(NetworkPolicySettings{}, NetworkKind::Unmetered, true);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Auto);
    EXPECT_TRUE(D.bPrefetch);
    EXPECT_TRUE(D.bDownloads);
    EXPECT_TRUE(D.bBackgroundSync);
}

TEST(NetworkMonitor, ConditionsCallbackFiresOnKindAndDataSaverChanges) {
    NetworkMonitor Monitor(NetworkMonitor::HostDriven{}, true);
    int Conditions = 0;
    std::vector<bool> Online;
    Monitor.SetChangeCallback([&](const bool bOnline) { Online.push_back(bOnline); });
    Monitor.SetConditionsCallback([&] { ++Conditions; });
    Monitor.SetHostState(true, true, false); // nothing changed
    EXPECT_EQ(Conditions, 0);
    Monitor.SetHostState(true, false, false); // Wi-Fi -> mobile data
    EXPECT_EQ(Conditions, 1);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Metered);
    Monitor.SetHostState(true, false, true); // Data Saver on
    EXPECT_EQ(Conditions, 2);
    EXPECT_TRUE(Monitor.IsDataSaver());
    Monitor.SetHostState(false, false, true); // offline
    EXPECT_EQ(Conditions, 3);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Offline);
    Monitor.SetOnline(true);
    EXPECT_EQ(Conditions, 4);
    EXPECT_EQ(Online, (std::vector<bool>{false, true})) << "the online callback still fires only on online flips";
}

TEST(OfflineDownloader, HeldQueueWaitsAndResumesWithoutCountingFailures) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Testing::TestTempDir("ytm-cache-tests") / "offline-held";
    std::filesystem::remove_all(Dir);
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 64ull * 1024 * 1024);
    ASSERT_TRUE(Cache) << Cache.error().ToString();
    const std::vector<std::uint8_t> Bytes(4096, 0x5A);

    std::mutex M;
    std::condition_variable_any Cv;
    bool bFirstStarted = false;
    std::atomic<int> Fetches{0};
    std::vector<DownloadProgress> Seen;
    OfflineDownloader Downloads(
        **Cache,
        [&](const std::string& Id, const std::stop_token& Token) -> Result<DownloadSource> {
            ++Fetches;
            if (Id == "slowTrack01" && Fetches.load() == 1) {
                // The first attempt blocks until the hold cancels it.
                std::unique_lock Lock(M);
                bFirstStarted = true;
                Cv.notify_all();
                Cv.wait(Lock, Token, [] { return false; });
                return MakeError(ErrorCode::Cancelled, "cancelled");
            }
            return Testing::SourceOf(Bytes);
        },
        {.OnProgress = [&](const DownloadProgress& P) {
            std::scoped_lock Lock(M);
            Seen.push_back(P);
            Cv.notify_all();
        }, .OnItem = {}});
    Downloads.Enqueue({{.VideoId = "slowTrack01"}, {.VideoId = "nextTrack01"}});
    {
        std::unique_lock Lock(M);
        ASSERT_TRUE(Cv.wait_for(Lock, 5s, [&] { return bFirstStarted; }));
    }
    Downloads.SetHeld(true); // mobile data with "Download using mobile data" off
    EXPECT_TRUE(Downloads.IsHeld());
    {
        std::unique_lock Lock(M);
        ASSERT_TRUE(Cv.wait_for(Lock, 5s, [&] { return !Seen.empty(); }));
        EXPECT_TRUE(Seen.back().bWaitingForNetwork);
        EXPECT_EQ(Seen.back().Done, 0);
        EXPECT_EQ(Seen.back().Failed, 0) << "the cancelled download isn't a failure";
        EXPECT_EQ(Seen.back().Total, 2);
    }
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(Fetches.load(), 1) << "nothing starts while held";
    EXPECT_TRUE(Downloads.IsPending("slowTrack01")) << "back in the queue";

    Downloads.SetHeld(false); // Wi-Fi again
    Downloads.WaitIdle();
    EXPECT_EQ(Fetches.load(), 3) << "the cancelled track is fetched again, then the next";
    EXPECT_TRUE(Downloads.IsDownloaded("slowTrack01"));
    EXPECT_TRUE(Downloads.IsDownloaded("nextTrack01"));
    std::scoped_lock Lock(M);
    ASSERT_FALSE(Seen.empty());
    EXPECT_TRUE(Seen.back().bFinished);
    EXPECT_EQ(Seen.back().Done, 2);
    EXPECT_EQ(Seen.back().Failed, 0);
    EXPECT_FALSE(Seen.back().bWaitingForNetwork);
}

TEST(NetworkPolicy, EngineFollowsTheHostsNetworkKindAndDataSaver) {
    auto Host = std::make_shared<FakeAndroidHost>();
    Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = false}); // starts on mobile data
    {
        auto Created = Engine::Create(Headless(), Host);
        ASSERT_TRUE(Created) << Created.error().ToString();
        Engine& E = **Created;
        NetworkPolicyDecision D = E.GetNetworkPolicy();
        EXPECT_EQ(D.Kind, NetworkKind::Metered);
        EXPECT_EQ(D.StreamQuality, AudioQuality::Normal);
        EXPECT_FALSE(D.bPrefetch);
        EXPECT_FALSE(D.bDownloads);

        std::mutex M;
        std::vector<NetworkPolicyDecision> Seen;
        auto Sub = E.Events().Subscribe<Events::NetworkPolicyChanged>([&](const Events::NetworkPolicyChanged& Changed) {
            std::scoped_lock Lock(M);
            Seen.push_back(Changed.Decision);
        });
        const auto Count = [&] {
            std::scoped_lock Lock(M);
            return Seen.size();
        };
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = true}); // Wi-Fi
        D = E.GetNetworkPolicy();
        EXPECT_EQ(D.Kind, NetworkKind::Unmetered);
        EXPECT_EQ(D.StreamQuality, AudioQuality::Auto);
        EXPECT_TRUE(D.bPrefetch);
        EXPECT_TRUE(D.bDownloads);
        EXPECT_TRUE(E.Playback().IsPrefetchAllowed());
        ASSERT_TRUE(WaitUntil([&] { return Count() == 1; }, 5s));

        // Mobile data with Data Saver, the user's mobile quality "same as Wi-Fi" (Auto): capped.
        NetworkPolicySettings Settings = E.GetNetworkPolicySettings();
        Settings.MeteredQuality = AudioQuality::Auto;
        Settings.bMeteredPrefetch = true;
        E.SetNetworkPolicy(Settings);
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = false, .bDataSaver = true});
        D = E.GetNetworkPolicy();
        EXPECT_TRUE(D.bDataSaver);
        EXPECT_EQ(D.StreamQuality, AudioQuality::Normal);
        EXPECT_FALSE(D.bPrefetch);
        EXPECT_FALSE(E.Playback().IsPrefetchAllowed());
        ASSERT_TRUE(WaitUntil([&] { return Count() == 3; }, 5s)); // v24: the settings alone are an event too (Android saves them)

        // A settings change applies at once on the current network.
        Settings.MeteredQuality = AudioQuality::High;
        Settings.bDownloadsUnmeteredOnly = false;
        E.SetNetworkPolicy(Settings);
        D = E.GetNetworkPolicy();
        EXPECT_EQ(D.StreamQuality, AudioQuality::High);
        EXPECT_TRUE(D.bDownloads);
        ASSERT_TRUE(WaitUntil([&] { return Count() == 4; }, 5s));
        E.SetNetworkPolicy(Settings); // same settings: no event
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = false, .bDataSaver = true}); // same network: no event
        std::this_thread::sleep_for(100ms);
        EXPECT_EQ(Count(), 4u);
    }
    EXPECT_FALSE(Host->HasListener());
}

TEST(NetworkPolicy, DesktopEngineKeepsItsQualityAndNeverMeters) {
    EngineOptions Options = Headless();
    Options.Quality = AudioQuality::Low;
    auto Created = Engine::Create(Options);
    ASSERT_TRUE(Created) << Created.error().ToString();
    const NetworkPolicyDecision D = (*Created)->GetNetworkPolicy();
    EXPECT_NE(D.Kind, NetworkKind::Metered) << "the polling monitor knows no metered networks";
    EXPECT_FALSE(D.bDataSaver);
    EXPECT_EQ(D.StreamQuality, AudioQuality::Low) << "playback.quality, as before v22";
    EXPECT_EQ(D.DownloadQuality, AudioQuality::Auto);
}
