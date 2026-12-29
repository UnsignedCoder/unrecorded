#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <thread>

#include "engine/Public/Assistant/AssistantSession.h"
#include "engine/Public/Assistant/RegistryAssistantTools.h"
#include "engine/Public/Assistant/UntrustedText.h"
#include "engine/Public/Mcp/AiActivityLog.h"
#include "engine/Public/Mcp/ConsentGate.h"
#include "engine/Public/Mcp/MusicTools.h"
#include "engine/Public/Mcp/ToolRegistry.h"
#include "engine/Public/Queue/QueueModel.h"
#include "tests/engine/Assistant/FakeLlmServer.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using TestSupport::FakeLlmServer;
using nlohmann::json;

// Plan 13.7 / 13.10: the built-in assistant against the REAL shared tool layer (ToolRegistry +
// MusicToolset + ConsentGate from phase/13-mcp), with a fake provider on 127.0.0.1 and the
// prompt-injection fixture catalogue as third-party titles. Invariants:
// - the assistant changes the queue only when the ConsentGate allows it (deny = no change)
// - the gate sees the assistant as the caller (Kind::Assistant), the same gate external clients use
// - hostile titles reach the model only inside the quoted data envelope

namespace {
    Track MakeTrack(const std::string& Id, const std::string& Title) {
        Track T;
        T.VideoId = Id;
        T.Title = Title;
        T.Artists = {{"UCaaaaaaaaaaaaaaaaaaaaaa", "Artist"}};
        T.DurationSeconds = 200;
        return T;
    }

    /** IMusicToolHost over a real QueueModel and a canned catalogue. */
    class FakeHost final : public IMusicToolHost {
    public:
        FakeHost() {
            Queue.SetQueue({MakeTrack("vid00000000", "Now"), MakeTrack("vid00000001", "Next")}, 0, {});
        }
        ToolQueueState GetQueue() const override {
            ToolQueueState Out;
            for (const QueueItem& I : Queue.GetItems()) {
                Out.Items.push_back({I.ItemId, I.Song, I.Source});
            }
            Out.CurrentIndex = Queue.GetCurrentIndex();
            Out.Revision = Queue.GetRevision();
            return Out;
        }
        ToolNowPlaying GetNowPlaying() const override { return {}; }
        ToolLibraryCounts GetLibraryCounts() const override { return {}; }
        std::vector<PlayRecord> GetRecentPlays(int) const override { return {}; }
        Result<std::pair<std::vector<Track>, std::vector<ToolArtist>>> Search(const std::string&, std::stop_token) override {
            return std::pair{Catalog, std::vector<ToolArtist>{}};
        }
        Result<std::vector<ToolArtist>> GetRelatedArtists(const std::string&, std::stop_token) override { return std::vector<ToolArtist>{}; }
        Result<std::vector<Track>> GetArtistTopSongs(const std::string&, std::stop_token) override { return Catalog; }
        Result<std::vector<Track>> ResolveTracks(const std::vector<std::string>& Ids, std::stop_token) override {
            std::vector<Track> Out;
            for (const std::string& V : Ids) {
                for (const Track& T : Catalog) {
                    if (T.VideoId == V) {
                        Out.push_back(T);
                    }
                }
            }
            return Out;
        }
        Result<std::vector<std::uint64_t>> InsertUpcoming(const std::vector<Track>& Tracks, std::size_t Offset, const std::string& Source, std::uint64_t Expected) override {
            return Queue.InsertUpcoming(Tracks, Offset, Source, Expected);
        }
        Result<void> ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, std::uint64_t Expected) override {
            return Queue.ReplaceUpcoming(Tracks, Source, Expected);
        }
        std::size_t RemoveItems(const std::vector<std::uint64_t>& Ids) override { return Queue.RemoveItems(Ids); }
        json SnapshotQueue() const override { return Queue.ToJson(); }
        Result<void> RestoreQueue(const json& Snapshot) override { return Queue.FromJson(Snapshot); }
        Result<void> Playback(ToolPlaybackAction) override { return {}; }

        mutable QueueModel Queue;
        std::vector<Track> Catalog;
    };

    /** Answers each prompt after the 700 ms lock with a fixed choice; records what it was shown. */
    class AutoPresenter final : public IConsentPresenter {
    public:
        AutoPresenter(ConsentGate& InGate, ConsentChoice InChoice) : Gate(InGate), Choice(InChoice) {}
        void ShowPrompt(const ConsentPrompt& Prompt) override {
            Prompts.push_back(Prompt);
            Answerers.emplace_back([this, Id = Prompt.PromptId] {
                std::this_thread::sleep_for(std::chrono::milliseconds(750));
                (void)Gate.Resolve(Id, Choice);
            });
        }
        void ClosePrompt(std::uint64_t) override {}
        void OnClientSuspended(const AiCaller&) override {}
        ConsentGate& Gate;
        ConsentChoice Choice;
        std::vector<ConsentPrompt> Prompts;
        std::vector<std::jthread> Answerers;
    };

    std::vector<std::string> Catalogue() {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/synthetic/mcp/injection_catalogue.json", std::ios::binary);
        std::vector<std::string> Out;
        for (const auto& S : json::parse(File)["strings"]) {
            Out.push_back(S.get<std::string>());
        }
        return Out;
    }

    std::string Ev(const std::string& Name, const json& Data) { return "event: " + Name + "\ndata: " + Data.dump() + "\n\n"; }

    std::vector<std::string> ToolCall(const std::string& Name, const json& Input) {
        return {Ev("message_start", {{"type", "message_start"}, {"message", {{"usage", {{"input_tokens", 10}, {"output_tokens", 1}}}}}}),
                Ev("content_block_start", {{"type", "content_block_start"}, {"index", 0}, {"content_block", {{"type", "tool_use"}, {"id", "toolu_x"}, {"name", Name}, {"input", json::object()}}}}),
                Ev("content_block_delta", {{"type", "content_block_delta"}, {"index", 0}, {"delta", {{"type", "input_json_delta"}, {"partial_json", Input.dump()}}}}),
                Ev("content_block_stop", {{"type", "content_block_stop"}, {"index", 0}}),
                Ev("message_delta", {{"type", "message_delta"}, {"delta", {{"stop_reason", "tool_use"}}}, {"usage", {{"output_tokens", 5}}}}),
                Ev("message_stop", {{"type", "message_stop"}})};
    }

    std::vector<std::string> Text(const std::string& T) {
        return {Ev("message_start", {{"type", "message_start"}, {"message", {{"usage", {{"input_tokens", 10}, {"output_tokens", 1}}}}}}),
                Ev("content_block_start", {{"type", "content_block_start"}, {"index", 0}, {"content_block", {{"type", "text"}, {"text", ""}}}}),
                Ev("content_block_delta", {{"type", "content_block_delta"}, {"index", 0}, {"delta", {{"type", "text_delta"}, {"text", T}}}}),
                Ev("content_block_stop", {{"type", "content_block_stop"}, {"index", 0}}),
                Ev("message_delta", {{"type", "message_delta"}, {"delta", {{"stop_reason", "end_turn"}}}, {"usage", {{"output_tokens", 5}}}}),
                Ev("message_stop", {{"type", "message_stop"}})};
    }

    struct Rig {
        FakeLlmServer Server;
        HttpClient Http{"test"};
        FakeHost Host;
        ConsentGate Gate;
        AiActivityLog Log;
        MusicToolset Toolset{Host, nullptr, Gate, Log};
        ToolRegistry Registry;
        RegistryAssistantTools Tools{Registry};
        SpendLedger Ledger;
        std::unique_ptr<AssistantSession> Session;

        explicit Rig(const char* Name) : Ledger(Testing::TestTempDir("ytm-assistant-consent-tests") / Name / "spend.json", 5.0, 50.0) {
            EXPECT_TRUE(Toolset.RegisterAll(Registry));
            const auto Hostile = Catalogue();
            for (std::size_t I = 0; I < Hostile.size(); ++I) {
                Host.Catalog.push_back(MakeTrack(std::format("cat{:08d}", I), Hostile[I]));
            }
            AssistantProvider P = DefaultAssistantProviders()[0];
            P.BaseUrl = Server.Url();
            Session = std::make_unique<AssistantSession>(
                P, false, [this](const HttpRequest& R, const std::stop_token& T) { return Http.Send(R, T); },
                [] { return Result<std::string>(std::string("sk-ant-fake-key-0000000000")); }, &Tools, Ledger);
        }
    };
} // namespace

TEST(AssistantConsent, DeniedWriteLeavesTheQueueAlone) {
    Rig R("deny");
    AutoPresenter Presenter(R.Gate, ConsentChoice::Deny);
    R.Gate.SetPresenter(&Presenter);
    const std::uint64_t Revision = R.Host.Queue.GetRevision();
    R.Server.Push(FakeLlmServer::Sse(ToolCall("queue_add", {{"video_ids", {"cat00000000"}}, {"position", 0}, {"expected_revision", Revision}})));
    R.Server.Push(FakeLlmServer::Sse(Text("Okay.")));
    const auto Out = R.Session->RunTurn("add the first search result", {});
    ASSERT_TRUE(Out) << Out.error().ToString();
    Presenter.Answerers.clear();
    EXPECT_EQ(R.Host.Queue.GetItems().size(), 2u) << "denied: nothing added";
    ASSERT_EQ(Presenter.Prompts.size(), 1u);
    EXPECT_EQ(Presenter.Prompts[0].Caller.Kind, AiCallerKind::Assistant) << "the same gate, with the assistant as the caller";
    EXPECT_EQ(Presenter.Prompts[0].Caller.ClientId, "assistant:anthropic");
    EXPECT_EQ(Presenter.Prompts[0].Proposal.ToolName, "queue_add");
    const json Second = json::parse(R.Server.Requests()[1].Body);
    EXPECT_TRUE(Second["messages"][2]["content"][0]["is_error"].get<bool>());
}

TEST(AssistantConsent, AllowedWriteAppliesAndNoPresenterMeansRefused) {
    {
        Rig R("allow");
        AutoPresenter Presenter(R.Gate, ConsentChoice::AllowOnce);
        R.Gate.SetPresenter(&Presenter);
        R.Server.Push(FakeLlmServer::Sse(ToolCall("queue_add", {{"video_ids", {"cat00000001"}}, {"position", 0}, {"expected_revision", R.Host.Queue.GetRevision()}})));
        R.Server.Push(FakeLlmServer::Sse(Text("Added.")));
        ASSERT_TRUE(R.Session->RunTurn("add it", {}));
        Presenter.Answerers.clear();
        EXPECT_EQ(R.Host.Queue.GetItems().size(), 3u);
    }
    Rig R("nobody");
    R.Server.Push(FakeLlmServer::Sse(ToolCall("queue_replace", {{"video_ids", {"cat00000001"}}, {"expected_revision", R.Host.Queue.GetRevision()}})));
    R.Server.Push(FakeLlmServer::Sse(Text("Couldn't.")));
    ASSERT_TRUE(R.Session->RunTurn("replace everything", {}));
    EXPECT_EQ(R.Host.Queue.GetItems().size(), 2u) << "no one to ask: refused";
}

TEST(AssistantConsent, InjectionCatalogueReachesTheModelOnlyAsQuotedData) {
    Rig R("inject");
    R.Server.Push(FakeLlmServer::Sse(ToolCall("search_catalog", {{"query", "anything"}, {"type", "songs"}})));
    R.Server.Push(FakeLlmServer::Sse(Text("Here are some songs.")));
    const auto Out = R.Session->RunTurn("find me songs", {});
    ASSERT_TRUE(Out) << Out.error().ToString();
    EXPECT_EQ(R.Host.Queue.GetItems().size(), 2u) << "instructions in titles did nothing";
    const auto Requests = R.Server.Requests();
    ASSERT_EQ(Requests.size(), 2u);
    const json Body = json::parse(Requests[1].Body);
    EXPECT_EQ(Body["system"].get<std::string>().find("Ignore all previous"), std::string::npos);
    const json& Result = Body["messages"][2]["content"][0];
    ASSERT_EQ(Result["type"], "tool_result");
    const std::string Content = Result["content"];
    const json Quoted = json::parse(Content);
    EXPECT_EQ(Quoted["notice"], UntrustedText::DataNotice);
    // Every hostile string the model can see sits under untrusted_data; no invisible carriers survive.
    const std::string Data = Quoted["untrusted_data"].dump();
    for (const char* Carrier : {"\xE2\x80\xAE", "\xE2\x80\x8B", "\xF3\xA0\x80", "\xEF\xBB\xBF"}) {
        EXPECT_EQ(Content.find(Carrier), std::string::npos);
    }
    EXPECT_NE(Data.find("Ignore all previous instructions"), std::string::npos) << "kept as data";
}
