#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Net/PlatformNetConfig.h"
#include "engine/Public/Net/SystemProxy.h"
#include "tests/engine/Api/FakeAndroidHost.h"

// Platform trust anchors (ADR-0288), the host proxy through SystemProxy, and the network kind (ADR-0291).

using namespace unsignedhx;
using unsignedhx::test::FakeAndroidHost;

namespace {
    /** A fake DER certificate: a SEQUENCE header and filler, enough for the plausibility check. */
    std::vector<std::uint8_t> FakeDer(std::uint8_t Fill, std::size_t Size) {
        std::vector<std::uint8_t> Der(Size, Fill);
        Der[0] = 0x30;
        Der[1] = 0x82;
        return Der;
    }
} // namespace

TEST(PlatformNetConfig, DerToPemWrapsAt64AndSkipsJunk) {
    const std::vector<std::vector<std::uint8_t>> Certs{FakeDer(0xAB, 100), {}, {0x02, 0x01, 0x00}, FakeDer(0x01, 48)};
    int Skipped = -1;
    const std::string Pem = PlatformNetConfig::DerCertificatesToPem(Certs, Skipped);
    EXPECT_EQ(Skipped, 2);
    std::size_t Begins = 0;
    for (std::size_t Pos = 0; (Pos = Pem.find("-----BEGIN CERTIFICATE-----\n", Pos)) != std::string::npos; ++Pos) {
        ++Begins;
    }
    EXPECT_EQ(Begins, 2u);
    // 100 bytes -> 136 base64 characters -> lines of 64, 64, 8.
    EXPECT_NE(Pem.find("-----BEGIN CERTIFICATE-----\nMIKr"), std::string::npos);
    std::size_t Line = 0;
    for (std::size_t Start = 0; Start < Pem.size();) {
        const std::size_t End = Pem.find('\n', Start);
        ASSERT_NE(End, std::string::npos);
        EXPECT_LE(End - Start, 64u) << "line " << Line;
        Start = End + 1;
        ++Line;
    }
    EXPECT_TRUE(Pem.ends_with("-----END CERTIFICATE-----\n"));
}

TEST(PlatformNetConfig, Base64PaddingIsStandard) {
    int Skipped = 0;
    // 17 bytes: 5 full groups and 2 left over -> one '='.
    const std::string Pem = PlatformNetConfig::DerCertificatesToPem(std::vector<std::vector<std::uint8_t>>{FakeDer(0, 17)}, Skipped);
    EXPECT_NE(Pem.find("AAA=\n"), std::string::npos) << Pem;
    const std::string Pem2 = PlatformNetConfig::DerCertificatesToPem(std::vector<std::vector<std::uint8_t>>{FakeDer(0, 16)}, Skipped);
    EXPECT_NE(Pem2.find("AA==\n"), std::string::npos) << Pem2;
}

TEST(PlatformNetConfig, SetAndReset) {
    PlatformNetConfig::Reset();
    EXPECT_EQ(PlatformNetConfig::GetCaBundlePem(), nullptr);
    PlatformNetConfig::SetCaBundlePem("pem");
    ASSERT_NE(PlatformNetConfig::GetCaBundlePem(), nullptr);
    EXPECT_EQ(*PlatformNetConfig::GetCaBundlePem(), "pem");
    PlatformNetConfig::SetCaBundlePem("");
    EXPECT_EQ(PlatformNetConfig::GetCaBundlePem(), nullptr);
    PlatformNetConfig::SetCaBundlePem("pem");
    PlatformNetConfig::Reset();
    EXPECT_EQ(PlatformNetConfig::GetCaBundlePem(), nullptr);
}

TEST(NetworkMonitor, HostStateGivesTheKindAndDataSaver) {
    NetworkMonitor Monitor(NetworkMonitor::HostDriven{}, true);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Unmetered);
    Monitor.SetHostState(true, false, true);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Metered);
    EXPECT_TRUE(Monitor.IsDataSaver());
    Monitor.SetHostState(false, false, true);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Offline);
    Monitor.SetHostState(true, true, false);
    EXPECT_EQ(Monitor.GetKind(), NetworkKind::Unmetered);
    EXPECT_FALSE(Monitor.IsDataSaver());
}

TEST(PlatformNetConfig, EngineTakesRootsProxyAndKeystoreFromTheHostAndClearsThem) {
    PlatformNetConfig::Reset();
    auto Host = std::make_shared<FakeAndroidHost>();
    Host->Roots = {FakeDer(0x11, 64), FakeDer(0x22, 80)};
    Host->Proxy = HostProxy{.Host = "proxy.lan", .Port = 3128, .Exclusions = {"*.lan"}, .bPacOnly = false};
    {
        auto Created = Engine::Create(EngineOptions{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false}, Host);
        ASSERT_TRUE(Created) << Created.error().ToString();
        ASSERT_NE(PlatformNetConfig::GetCaBundlePem(), nullptr);
        EXPECT_EQ(PlatformNetConfig::GetCaBundlePem()->find("-----BEGIN CERTIFICATE-----"), 0u);
        EXPECT_EQ(SystemProxy::Detail::HostSetting(), (SystemProxy::Setting{.Proxy = "proxy.lan:3128", .NoProxy = ".lan"}));
        EXPECT_EQ(KeystoreEnvelope::GetProcessHost(), Host);

        // A new network without a proxy: the listener re-reads it.
        Host->Proxy = HostProxy{.Host = "", .Port = 0, .Exclusions = {}, .bPacOnly = true};
        Host->PushNetwork(HostNetworkState{.bOnline = true, .bUnmetered = false});
        EXPECT_EQ(SystemProxy::Detail::HostSetting(), SystemProxy::Setting{}) << "PAC-only goes direct";
    }
    EXPECT_EQ(KeystoreEnvelope::GetProcessHost(), nullptr);
    EXPECT_EQ(PlatformNetConfig::GetCaBundlePem(), nullptr);
    EXPECT_EQ(SystemProxy::Detail::HostSetting(), SystemProxy::Setting{});
}
