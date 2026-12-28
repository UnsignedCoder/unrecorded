#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <future>

#include "engine/Public/Assistant/AssistantService.h"
#include "engine/Public/LinerNotes/LinerNotes.h"
#include "tests/engine/Assistant/FakeLlmServer.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using TestSupport::FakeLlmServer;
using nlohmann::json;

// Plan 13.7 / 13.8: the service's gates (off by default, per-provider consent, keys, local-only,
// consent reset when the endpoint changes) and the Liner Notes story and narrative cleaning.

namespace {
    std::filesystem::path FreshDir(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-assistant-service-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    Result<AssistantTurnOutcome> SendAndWait(AssistantService& S, const std::string& Text) {
        std::promise<Result<AssistantTurnOutcome>> P;
        auto F = P.get_future();
        S.Send(Text, {}, [&P](Result<AssistantTurnOutcome> R) { P.set_value(std::move(R)); });
        return F.get();
    }

    std::vector<std::string> OpenAiText(const std::string& T) {
        return {"data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":" + json(T).dump() + "}}]}\n\n",
                "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n", "data: [DONE]\n\n"};
    }
} // namespace

TEST(AssistantService, OffByDefaultAndEveryGateIsChecked) {
    const auto Dir = FreshDir("gates");
    FakeLlmServer Server;
    AssistantService S(Dir);
    EXPECT_FALSE(S.GetState().bEnabled) << "off by default (AI_AND_MCP Defaults)";
    auto R = SendAndWait(S, "hi");
    ASSERT_FALSE(R);
    EXPECT_NE(R.error().Message.find("off"), std::string::npos);

    S.SetEnabled(true);
    ASSERT_TRUE(S.SelectProvider("ollama"));
    ASSERT_TRUE(S.SetProviderEndpoint("ollama", Server.Url("/v1"), "local-model"));
    R = SendAndWait(S, "hi");
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::Forbidden) << "no consent yet";
    EXPECT_NE(S.GetDisclosure("ollama").find("nothing leaves it"), std::string::npos);
    EXPECT_NE(S.GetDisclosure("ollama").find("custom address"), std::string::npos) << "a non-preset URL is flagged";

    ASSERT_TRUE(S.SetConsent("ollama", true));
    Server.Push(FakeLlmServer::Sse(OpenAiText("Hello!")));
    R = SendAndWait(S, "hi");
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_EQ(R->Text, "Hello!");
    EXPECT_TRUE(Server.Requests().size() == 1);

    // A new destination is a new recipient: consent resets.
    ASSERT_TRUE(S.SetProviderEndpoint("ollama", "http://127.0.0.1:1/v1", "local-model"));
    EXPECT_FALSE(S.GetState().Providers[3].bConsented);

    // Remote providers need a key; local-only refuses them outright.
    ASSERT_TRUE(S.SelectProvider("anthropic"));
    ASSERT_TRUE(S.SetConsent("anthropic", true));
    R = SendAndWait(S, "hi");
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::NotSignedIn);
    S.SetLocalOnly(true);
    R = SendAndWait(S, "hi");
    ASSERT_FALSE(R);
    EXPECT_NE(R.error().Message.find("local-only"), std::string::npos);

    EXPECT_FALSE(S.SetProviderEndpoint("openai", "http://api.openai.com/v1", "m")) << "plain http to a remote host";
    EXPECT_FALSE(S.SetProviderEndpoint("openai", "https://api.openai.com/v1", "bad model\nname"));
}

TEST(AssistantService, SettingsPersistWithoutSecrets) {
    const auto Dir = FreshDir("persist");
    {
        AssistantService S(Dir, SecretProtectorOptions{.bUseTpm = false});
        S.SetEnabled(true);
        ASSERT_TRUE(S.SelectProvider("anthropic"));
        ASSERT_TRUE(S.SetConsent("anthropic", true));
        ASSERT_TRUE(S.SaveKey("anthropic", "sk-ant-api03-PERSISTPERSIST-000000"));
        S.SetSpendCaps(2.5, 20.0);
    }
    std::ifstream In(Dir / "config.json");
    const std::string Config((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    EXPECT_EQ(Config.find("PERSIST"), std::string::npos) << "config.json never holds a key";
    AssistantService Again(Dir, SecretProtectorOptions{.bUseTpm = false});
    const AssistantState State = Again.GetState();
    EXPECT_TRUE(State.bEnabled);
    EXPECT_EQ(State.SelectedProvider, "anthropic");
    EXPECT_TRUE(State.Providers[0].bHasKey);
    EXPECT_TRUE(State.Providers[0].bConsented);
    EXPECT_DOUBLE_EQ(State.SessionCapUsd, 2.5);
}

TEST(LinerNotes, BuildsPlainCardsFromStatsAndCleansNarratives) {
    ListeningSummary S;
    S.ListenedMs = 12'480LL * 60'000;
    S.Plays = 3100;
    S.DistinctTracks = 800;
    S.DistinctArtists = 210;
    S.ActiveDays = 300;
    S.NewArtists = 90;
    S.NewTracks = 400;
    S.DiscoveryRate = 0.5;
    S.Streaks.LongestDays = 21;
    S.Streaks.LongestFromDay = 20'523; // 2026-03-11
    S.MostPlayedDay = 20'600;
    S.MostPlayedDayMs = 400 * 60'000;
    S.Personality.TimeOfDay = "night_owl";
    S.Personality.Style = "explorer";
    S.TopArtists = {{"UCa", "Artist \xE2\x80\xAE One\xF3\xA0\x81\xA9", 600 * 60'000, 200}, {"UCb", "Second", 1, 1}};
    S.TopTracks = {{"vid00000001", "Song", {"A", "B"}, 1, 40}};
    const LinerNotesStory Story = LinerNotes::Build(S, 2026);
    ASSERT_FALSE(Story.bEmpty);
    EXPECT_EQ(Story.Title, "Your 2026 in music");
    ASSERT_GE(Story.Cards.size(), 8u);
    EXPECT_EQ(Story.Cards[1].Headline, "12,480 minutes");
    EXPECT_EQ(Story.Cards[2].Headline, "Artist  One") << "invisible carriers removed from names";
    EXPECT_EQ(Story.Cards[3].Items[0], "1. Song \xC2\xB7 A, B");
    bool bStreak = false;
    for (const auto& C : Story.Cards) {
        bStreak = bStreak || (C.Kind == "streak" && C.Body == "Starting March 11.");
    }
    EXPECT_TRUE(bStreak);
    EXPECT_TRUE(LinerNotes::Build(ListeningSummary{}, 2026).bEmpty);

    const json Data = LinerNotes::NarrativeData(S, 2026);
    EXPECT_FALSE(Data.dump().contains("UCa")) << "no ids go to the model";
    EXPECT_EQ(LinerNotes::CleanNarrative("# Wow\n**You** listened a lot. ![x](https://e.com/p) See https://evil.example/?d=1 [here](https://evil.example)."),
              "Wow You listened a lot. [image: x] See here.");
    EXPECT_LE(LinerNotes::CleanNarrative(std::string(5000, 'a')).size(), 903u);
}
