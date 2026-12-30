#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "tests/engine/Api/FakeAndroidHost.h"

// The injected platform host (ADR-0251): the network seam through NetworkMonitor and the
// Engine, plus the fake the Android ports (Keystore 14.1.2, CA roots 14.1.3) will test against.

using namespace unsignedhx;
using namespace std::chrono_literals;
using unsignedhx::test::FakeAndroidHost;

namespace {
    EngineOptions Headless() {
        return EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false};
    }
    std::span<const std::uint8_t> Bytes(const std::string& S) {
        return {reinterpret_cast<const std::uint8_t*>(S.data()), S.size()};
    }
    template <typename P>
    bool WaitUntil(P Predicate, std::chrono::milliseconds Limit) {
        const auto Deadline = std::chrono::steady_clock::now() + Limit;
        while (!Predicate() && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(10ms);
        }
        return Predicate();
    }
} // namespace

TEST(NetworkMonitor, HostDrivenReportsOnlyChanges) {
    NetworkMonitor Monitor(NetworkMonitor::HostDriven{}, false);
    EXPECT_TRUE(Monitor.IsHostDriven());
    EXPECT_FALSE(Monitor.IsOnline());
    std::vector<bool> Seen;
    Monitor.SetChangeCallback([&](bool bOnline) { Seen.push_back(bOnline); });
    Monitor.SetOnline(false); // no change: no callback
    Monitor.SetOnline(true);
    Monitor.SetOnline(true);
    Monitor.SetOnline(false);
    Monitor.ReportNetworkFailure(); // no poller in this mode: nothing happens
    EXPECT_EQ(Seen, (std::vector<bool>{true, false}));
    EXPECT_FALSE(Monitor.IsOnline());
}

TEST(AndroidHost, FakeKeystoreRoundTripsAndRejectsTamperingAndLostKeys) {
    FakeAndroidHost Host;
    const std::string Secret = "cookie=value";
    Result<HostSealed> Sealed = Host.Seal("unrecorded.secrets.v1", Bytes(Secret), Bytes("UNRA1|cookies"));
    ASSERT_TRUE(Sealed) << Sealed.error().ToString();
    EXPECT_EQ(Sealed->Level, HostKeyLevel::Tee);
    EXPECT_EQ(Sealed->Iv.size(), 12u);
    EXPECT_EQ(Sealed->CiphertextWithTag.size(), Secret.size() + FakeAndroidHost::TagBytes);

    Result<std::vector<std::uint8_t>> Opened = Host.Open("unrecorded.secrets.v1", Sealed->Iv, Sealed->CiphertextWithTag, Bytes("UNRA1|cookies"));
    ASSERT_TRUE(Opened) << Opened.error().ToString();
    EXPECT_EQ(std::string(Opened->begin(), Opened->end()), Secret);

    EXPECT_EQ(Host.Open("unrecorded.secrets.v1", Sealed->Iv, Sealed->CiphertextWithTag, Bytes("UNRA1|cache")).error().Code, ErrorCode::CryptoError) << "AAD is bound";
    std::vector<std::uint8_t> Tampered = Sealed->CiphertextWithTag;
    Tampered[0] ^= 1;
    EXPECT_EQ(Host.Open("unrecorded.secrets.v1", Sealed->Iv, Tampered, Bytes("UNRA1|cookies")).error().Code, ErrorCode::CryptoError);

    Host.LoseKey("unrecorded.secrets.v1");
    EXPECT_EQ(Host.Open("unrecorded.secrets.v1", Sealed->Iv, Sealed->CiphertextWithTag, Bytes("UNRA1|cookies")).error().Code, ErrorCode::NotFound);
    EXPECT_TRUE(Host.DeleteKey("never-made"));
}

TEST(AndroidHost, DesktopEngineHasNoHostAndPolls) {
    auto Created = Engine::Create(Headless());
    ASSERT_TRUE(Created) << Created.error().ToString();
    (void)(*Created)->IsOnline(); // the desktop poller's answer; only that it is callable matters here
}

TEST(AndroidHost, EngineFollowsTheHostNetworkAndClearsItsListener) {
    auto Host = std::make_shared<FakeAndroidHost>();
    Host->PushNetwork(HostNetworkState{.bOnline = false});
    {
        auto Created = Engine::Create(Headless(), Host);
        ASSERT_TRUE(Created) << Created.error().ToString();
        Engine& E = **Created;
        EXPECT_FALSE(E.IsOnline()) << "starts from the host's current network";
        EXPECT_TRUE(Host->HasListener());

        std::atomic<int> Changes{0};
        std::atomic<bool> bLast{false};
        auto Sub = E.Events().Subscribe<Events::NetworkChanged>([&](const Events::NetworkChanged& N) {
            bLast = N.bOnline;
            ++Changes;
        });
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = false});
        EXPECT_TRUE(E.IsOnline());
        ASSERT_TRUE(WaitUntil([&] { return Changes.load() == 1; }, 5s));
        EXPECT_TRUE(bLast.load());
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bDataSaver = true}); // same online state: no event
        Host->PushNetwork(HostNetworkState{.bOnline = false});
        EXPECT_FALSE(E.IsOnline());
        ASSERT_TRUE(WaitUntil([&] { return Changes.load() == 2; }, 5s));
        EXPECT_FALSE(bLast.load());
    }
    EXPECT_FALSE(Host->HasListener()) << "the engine clears its listener before it goes away";
    Host->PushNetwork(HostNetworkState{.bOnline = true}); // safe after destruction
}
