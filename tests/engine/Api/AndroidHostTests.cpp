#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Net/SystemProxy.h"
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

TEST(SystemProxy, HostProxyBecomesCurlsProxyAndBypassList) {
    using SystemProxy::FromHost;
    EXPECT_EQ(FromHost(HostProxy{.Host = "proxy.corp.example", .Port = 3128, .Exclusions = {"*.corp.example", "localhost", "10.*"}}),
              (SystemProxy::Setting{.Proxy = "proxy.corp.example:3128", .NoProxy = ".corp.example,localhost,10.0.0.0/8"}));
    EXPECT_EQ(FromHost(HostProxy{.Host = "fd00::1", .Port = 8080}).Proxy, "[fd00::1]:8080");
    EXPECT_EQ(FromHost(HostProxy{.Host = "[fd00::1]", .Port = 8080}).Proxy, "[fd00::1]:8080");
    EXPECT_EQ(FromHost(HostProxy{.Host = "10.0.2.2", .Port = 8888, .Exclusions = {"host:8080", "a*b.example"}}),
              (SystemProxy::Setting{.Proxy = "10.0.2.2:8888", .NoProxy = ""})) << "patterns curl can't express keep the proxy";
    // Direct: PAC only, no host, bad port, anything that is not a bare host name.
    EXPECT_EQ(FromHost(HostProxy{.Host = "proxy.example", .Port = 3128, .bPacOnly = true}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "", .Port = 3128}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "proxy.example", .Port = 0}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "proxy.example", .Port = 65536}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "user:pw@evil.example", .Port = 80}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "http://proxy.example", .Port = 80}), SystemProxy::Setting{});
    EXPECT_EQ(FromHost(HostProxy{.Host = "proxy.example/path", .Port = 80}), SystemProxy::Setting{});
}

TEST(SystemProxy, EngineTakesTheHostProxyAtStartAndOnEveryNetworkChange) {
    auto Host = std::make_shared<FakeAndroidHost>();
    Host->Proxy = HostProxy{.Host = "proxy.example", .Port = 3128};
    Host->PushNetwork(HostNetworkState{.bOnline = true});
    {
        auto Created = Engine::Create(Headless(), Host);
        ASSERT_TRUE(Created) << Created.error().ToString();
        EXPECT_EQ(SystemProxy::Detail::HostSetting().Proxy, "proxy.example:3128");

        Host->Proxy = HostProxy{.Host = "other.example", .Port = 8080, .Exclusions = {"*.lan"}};
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = true});
        EXPECT_EQ(SystemProxy::Detail::HostSetting(), (SystemProxy::Setting{.Proxy = "other.example:8080", .NoProxy = ".lan"}));

        Host->Proxy = HostProxy{.bPacOnly = true};
        Host->PushNetwork(HostNetworkState{.bOnline = true});
        EXPECT_EQ(SystemProxy::Detail::HostSetting(), SystemProxy::Setting{}) << "a PAC script is never evaluated: direct";

        Host->Proxy.reset();
        Host->PushNetwork(HostNetworkState{.bOnline = true});
        EXPECT_EQ(SystemProxy::Detail::HostSetting(), SystemProxy::Setting{});
    }
    SystemProxy::SetHost(std::nullopt);
}
