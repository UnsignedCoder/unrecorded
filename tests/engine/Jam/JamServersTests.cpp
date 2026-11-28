#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Jam/JamServers.h"

using namespace unsignedhx;

namespace {
    /** A transport that answers REST calls from a function and records them; no sockets. */
    class FakeJamTransport final : public IJamTransport {
    public:
        std::function<Result<JamHttpResponse>(const std::string& Url)> Answer;
        std::vector<std::string> Calls;

        Result<JamHttpResponse> Request(std::string_view Method, const std::string& Url, const std::string&, std::chrono::milliseconds) override {
            Calls.push_back(std::string(Method) + " " + Url);
            return Answer(Url);
        }
        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string&, std::chrono::milliseconds) override {
            return MakeError(ErrorCode::NetworkUnavailable, "no sockets in this test");
        }
    };

    const std::string MetaBody = R"({"service":"unrecorded-jam","server_version":"0.2.0","protocol_versions":[1]})";

    std::string Eu() { return std::string(JamServers::FindBuiltin("eu-1")->Url); }
    std::string Us() { return std::string(JamServers::FindBuiltin("us-1")->Url); }
} // namespace

TEST(JamServers, BuiltinsAreHttpsAndKnown) {
    ASSERT_EQ(JamServers::Builtins().size(), 2u);
    for (const JamBuiltinServer& One : JamServers::Builtins()) {
        EXPECT_TRUE(One.Url.starts_with("https://")) << One.Url;
        EXPECT_FALSE(One.Label.empty());
        EXPECT_EQ(JamServers::FindBuiltin(One.Id), &One);
    }
    EXPECT_EQ(JamServers::FindBuiltin("mars-1"), nullptr);
    EXPECT_EQ(JamServers::FindBuiltin(""), nullptr);
}

TEST(JamServers, EffectiveChoice) {
    EXPECT_EQ(JamServers::EffectiveChoice("", ""), "auto");
    // Installs from before the built-in servers keep their own server.
    EXPECT_EQ(JamServers::EffectiveChoice("", "https://jam.example.org"), "custom");
    EXPECT_EQ(JamServers::EffectiveChoice("auto", "https://jam.example.org"), "auto");
    EXPECT_EQ(JamServers::EffectiveChoice("us-1", ""), "us-1");
    EXPECT_EQ(JamServers::EffectiveChoice("custom", ""), "custom");
    EXPECT_EQ(JamServers::EffectiveChoice("bogus", ""), "auto");
    EXPECT_EQ(JamServers::EffectiveChoice("bogus", "https://jam.example.org"), "custom");
}

TEST(JamServers, PlanCreate) {
    const JamServerPlan Auto = JamServers::PlanCreate("auto", "https://ignored.example");
    EXPECT_TRUE(Auto.bByLatency);
    EXPECT_EQ(Auto.Urls(), (std::vector<std::string>{Eu(), Us()}));

    const JamServerPlan One = JamServers::PlanCreate("us-1", "");
    EXPECT_FALSE(One.bByLatency);
    EXPECT_EQ(One.Urls(), std::vector<std::string>{Us()});

    EXPECT_EQ(JamServers::PlanCreate("custom", "https://jam.example.org").Urls(), std::vector<std::string>{"https://jam.example.org"});
    EXPECT_TRUE(JamServers::PlanCreate("custom", "").Urls().empty());
}

TEST(JamServers, PlanJoinTriesEveryBuiltinChosenFirst) {
    const JamServerPlan Auto = JamServers::PlanJoin("auto", "");
    EXPECT_TRUE(Auto.bByLatency);
    EXPECT_EQ(Auto.Urls().size(), 2u);

    const JamServerPlan Us1 = JamServers::PlanJoin("us-1", "");
    EXPECT_FALSE(Us1.bByLatency);
    EXPECT_EQ(Us1.Urls(), (std::vector<std::string>{Us(), Eu()}));

    // A custom server never leaks the token to the built-in ones.
    EXPECT_EQ(JamServers::PlanJoin("custom", "https://jam.example.org").Urls(), std::vector<std::string>{"https://jam.example.org"});
}

TEST(JamServers, OrderByLatency) {
    using P = JamServerProbe;
    EXPECT_EQ(JamServers::OrderByLatency({P{"a", 200.0}, P{"b", 120.0}}), (std::vector<std::string>{"b", "a"}));
    // Silent servers go last, in their original order; ties keep their order.
    EXPECT_EQ(JamServers::OrderByLatency({P{"a", std::nullopt}, P{"b", 50.0}, P{"c", std::nullopt}, P{"d", 50.0}}),
              (std::vector<std::string>{"b", "d", "a", "c"}));
    EXPECT_EQ(JamServers::OrderByLatency({P{"a", std::nullopt}, P{"b", std::nullopt}}), (std::vector<std::string>{"a", "b"}));
    EXPECT_TRUE(JamServers::OrderByLatency({}).empty());
}

TEST(JamServers, MeasureRttTakesTheFasterOfTwo) {
    FakeJamTransport Net;
    int N = 0;
    Net.Answer = [&](const std::string&) -> Result<JamHttpResponse> {
        // The first request pays for the handshakes.
        std::this_thread::sleep_for(std::chrono::milliseconds(++N == 1 ? 60 : 5));
        return JamHttpResponse{.Status = 200, .Body = MetaBody};
    };
    const std::optional<double> Rtt = JamServers::MeasureRtt(Net, "https://52.19.60.1", std::chrono::seconds(3));
    ASSERT_TRUE(Rtt.has_value());
    EXPECT_LT(*Rtt, 50.0);
    EXPECT_EQ(Net.Calls, (std::vector<std::string>{"GET https://52.19.60.1/meta", "GET https://52.19.60.1/meta"}));
}

TEST(JamServers, MeasureRttRejectsNonJamAndUnreachable) {
    FakeJamTransport Net;
    Net.Answer = [](const std::string&) -> Result<JamHttpResponse> { return JamHttpResponse{.Status = 200, .Body = R"({"service":"something-else"})"}; };
    EXPECT_FALSE(JamServers::MeasureRtt(Net, "https://jam.example.org", std::chrono::seconds(1)).has_value());

    Net.Answer = [](const std::string&) -> Result<JamHttpResponse> { return JamHttpResponse{.Status = 200, .Body = R"({"service":42})"}; };
    EXPECT_FALSE(JamServers::MeasureRtt(Net, "https://jam.example.org", std::chrono::seconds(1)).has_value());

    Net.Answer = [](const std::string&) -> Result<JamHttpResponse> { return JamHttpResponse{.Status = 503, .Body = "{}"}; };
    EXPECT_FALSE(JamServers::MeasureRtt(Net, "https://jam.example.org", std::chrono::seconds(1)).has_value());

    Net.Answer = [](const std::string&) -> Result<JamHttpResponse> { return MakeError(ErrorCode::NetworkUnavailable, "timed out"); };
    EXPECT_FALSE(JamServers::MeasureRtt(Net, "https://jam.example.org", std::chrono::seconds(1)).has_value());

    // Invalid URLs are never requested (plain http only for loopback).
    Net.Calls.clear();
    EXPECT_FALSE(JamServers::MeasureRtt(Net, "http://jam.example.org", std::chrono::seconds(1)).has_value());
    EXPECT_TRUE(Net.Calls.empty());
}

TEST(JamServers, AutoPicksTheFasterServer) {
    // What JamClient does for "auto": probe each candidate, then order.
    FakeJamTransport Net;
    Net.Answer = [](const std::string& Url) -> Result<JamHttpResponse> {
        std::this_thread::sleep_for(std::chrono::milliseconds(Url.find("34.224.92.182") != std::string::npos ? 40 : 2));
        return JamHttpResponse{.Status = 200, .Body = MetaBody};
    };
    const JamServerPlan Plan = JamServers::PlanCreate("auto", "");
    std::vector<JamServerProbe> Probes;
    for (const std::string& Url : Plan.Urls()) {
        Probes.push_back({.Url = Url, .RttMs = JamServers::MeasureRtt(Net, Url, std::chrono::seconds(3))});
    }
    EXPECT_EQ(JamServers::OrderByLatency(Probes).front(), Eu());
}

TEST(JamServers, EveryBuiltinServerIsPinnedWithTwoDistinctKeys) {
    // ADR-0190: a built-in server without a pinned key would silently be TLS-only again.
    std::vector<std::string_view> Seen;
    for (const JamBuiltinServer& One : JamServers::Builtins()) {
        for (const std::string_view Key : One.Keys) {
            ASSERT_EQ(Key.size(), 43u) << One.Id;
            EXPECT_EQ(std::ranges::find(Seen, Key), Seen.end()) << "key reused: " << Key;
            Seen.push_back(Key);
        }
        EXPECT_EQ(JamServers::TrustFor(One).PinnedKeys.size(), 2u);
    }
    EXPECT_EQ(JamServerAuth::Fingerprint(JamServers::FindBuiltin("eu-1")->Keys[0]), "bd33 3305 50d4 4d73");
    EXPECT_EQ(JamServerAuth::Fingerprint(JamServers::FindBuiltin("us-1")->Keys[0]), "526c 3b5d e3de 7428");
}

TEST(JamServers, BuiltinTrustNamesTheServerAndRequiresBinding) {
    for (const JamBuiltinServer& One : JamServers::Builtins()) {
        const JamServerTrust Trust = JamServers::TrustFor(One);
        EXPECT_EQ(Trust.ServerId, One.Id);
        EXPECT_TRUE(Trust.bRequireChannelBinding);
        for (const std::string& Key : Trust.PinnedKeys) {
            EXPECT_EQ(JamServerAuth::ParsePinnedKeys(Key)->size(), 1u) << Key;
        }
    }
    for (const JamServerTarget& T : JamServers::PlanJoin("auto", "").Servers) {
        EXPECT_FALSE(T.Label.empty());
        EXPECT_EQ(T.Trust.ServerId, T.Url == Eu() ? "eu-1" : "us-1");
    }
}

TEST(JamServers, CustomServerCarriesItsOwnPinOrNone) {
    const std::vector<std::string> Keys{"6kpsY-KcUgq-9VB7Ey7F-ZVHdq6-vnuSQh7qaRRG0iw"};
    const JamServerPlan Pinned = JamServers::PlanCreate("custom", "https://jam.example.org", Keys);
    ASSERT_EQ(Pinned.Servers.size(), 1u);
    EXPECT_EQ(Pinned.Servers[0].Trust.PinnedKeys, Keys);
    EXPECT_TRUE(Pinned.Servers[0].Trust.ServerId.empty());
    EXPECT_FALSE(Pinned.Servers[0].Trust.bRequireChannelBinding);
    EXPECT_EQ(JamServers::PlanJoin("custom", "https://jam.example.org", Keys).Servers[0].Trust.PinnedKeys, Keys);
    // Without a key the custom server is unverified (TLS only), as before.
    EXPECT_FALSE(JamServers::PlanCreate("custom", "https://jam.example.org").Servers[0].Trust.IsPinned());
    // A custom key never applies to the built-in servers.
    for (const JamServerTarget& T : JamServers::PlanCreate("auto", "", Keys).Servers) {
        EXPECT_NE(T.Trust.PinnedKeys, Keys);
    }
}
