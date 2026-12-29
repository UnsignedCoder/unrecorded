#include <gtest/gtest.h>

#include <condition_variable>
#include <deque>
#include <fstream>
#include <random>
#include <thread>

#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Mcp/ConsentGate.h"
#include "engine/Public/Mcp/McpServer.h"
#include "engine/Public/Mcp/OutputSanitizer.h"
#include "engine/Public/Mcp/ToolRegistry.h"

using namespace unsignedhx;
using Json = nlohmann::json;

namespace {
    /** Collects a session's output lines, thread-safe. */
    class Collector {
    public:
        McpSession::Sink Sink() {
            return [this](std::string Line) {
                {
                    std::scoped_lock Lock(Mutex);
                    Lines.push_back(std::move(Line));
                }
                Cv.notify_all();
            };
        }
        std::optional<std::string> Next(std::chrono::milliseconds Wait = std::chrono::milliseconds(3000)) {
            std::unique_lock Lock(Mutex);
            if (!Cv.wait_for(Lock, Wait, [this] { return !Lines.empty(); })) {
                return std::nullopt;
            }
            std::string Line = std::move(Lines.front());
            Lines.pop_front();
            return Line;
        }
        bool Empty() {
            std::scoped_lock Lock(Mutex);
            return Lines.empty();
        }

    private:
        std::mutex Mutex;
        std::condition_variable Cv;
        std::deque<std::string> Lines;
    };

    /** The small registry the core transcript uses (the real tools have their own tests). */
    void RegisterTestTools(ToolRegistry& Registry) {
        ASSERT_TRUE(Registry.Register({"echo", "Echo", "Echoes a word.",
                                       Json::parse(R"({"type":"object","properties":{"word":{"type":"string","maxLength":8}},"required":["word"],"additionalProperties":false})"),
                                       Json::parse(R"({"type":"object","properties":{"word":{"type":"string"}},"required":["word"]})"), {}, ToolKind::Read,
                                       [](const Json& Args, const ToolCallContext&) -> Result<ToolResult> {
                                           ToolResult R;
                                           R.Structured = {{"word", Args["word"]}};
                                           return R;
                                       }}));
        ASSERT_TRUE(Registry.Register({"slow", "Slow", "Reports progress.", Json::parse(R"({"type":"object","properties":{},"additionalProperties":false})"),
                                       Json::parse(R"({"type":"object","properties":{"done":{"type":"boolean"}},"required":["done"]})"), {}, ToolKind::Read,
                                       [](const Json&, const ToolCallContext& Context) -> Result<ToolResult> {
                                           Context.Progress(1, 2, "half");
                                           Context.Progress(1, 2, "not increasing: dropped");
                                           Context.Progress(2, 2, "");
                                           ToolResult R;
                                           R.Structured = {{"done", true}};
                                           return R;
                                       }}));
        ASSERT_TRUE(Registry.Register({"block_until_cancelled", "Block", "Waits for cancellation.",
                                       Json::parse(R"({"type":"object","properties":{},"additionalProperties":false})"), Json::parse(R"({"type":"object"})"), {},
                                       ToolKind::Read, [](const Json&, const ToolCallContext& Context) -> Result<ToolResult> {
                                           while (!Context.Cancel.stop_requested()) {
                                               std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                           }
                                           return MakeError(ErrorCode::Cancelled, "cancelled");
                                       }}));
    }

    McpResourceProvider TestResources() {
        McpResourceProvider P;
        P.Templates.push_back({"test://item/{n}", "item", "Item", "An item."});
        P.Read = [](const std::string& Uri, const AiCaller&, std::stop_token) -> Result<std::string> {
            if (Uri == "test://item/1") {
                return std::string(R"({"n":1})");
            }
            return MakeError(ErrorCode::NotFound, "no");
        };
        return P;
    }

    std::vector<McpPrompt> TestPrompts() {
        McpPrompt Greet{"greet", "Greet", "Greets.", {{"who", "Whom", true}}, [](const std::map<std::string, std::string>& Args) -> Result<std::string> {
                            return "Say hello to " + Mcp::SanitizeText(Args.at("who"), 40) + ".";
                        }};
        return {Greet};
    }

    McpServerConfig TestConfig() {
        McpServerConfig C;
        C.Version = "test";
        C.Instructions = "test instructions";
        C.Limits.PageSize = 2;
        C.Limits.RequestBurst = 1000;
        return C;
    }
} // namespace

TEST(McpCore, GoldenTranscript) {
    ToolRegistry Registry;
    RegisterTestTools(Registry);
    TaskPool Pool(2);
    Collector Out;
    McpSession Session(TestConfig(), Registry, TestPrompts(), TestResources(), Pool, AiCaller{"client-1", "client.exe"}, Out.Sink());

    std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/golden/mcp/core.transcript", std::ios::binary);
    ASSERT_TRUE(File) << "missing transcript";
    std::string Line;
    int LineNo = 0;
    while (std::getline(File, Line)) {
        ++LineNo;
        if (!Line.empty() && Line.back() == '\r') {
            Line.pop_back();
        }
        if (Line.empty() || Line[0] == '#') {
            continue;
        }
        if (Line.starts_with("-> ")) {
            Session.HandleMessage(Line.substr(3));
        } else if (Line.starts_with("<- ")) {
            const std::optional<std::string> Got = Out.Next();
            ASSERT_TRUE(Got) << "line " << LineNo << ": expected " << Line.substr(3) << " but nothing was sent";
            EXPECT_EQ(Json::parse(*Got), Json::parse(Line.substr(3))) << "line " << LineNo << "\n got: " << *Got;
        } else if (Line == "--") {
            Session.WaitIdle();
            EXPECT_TRUE(Out.Empty()) << "line " << LineNo << ": unexpected " << Out.Next().value_or("");
        } else {
            FAIL() << "bad transcript line " << LineNo;
        }
    }
    Session.WaitIdle();
    EXPECT_TRUE(Out.Empty());
    EXPECT_EQ(Session.GetCaller().SelfReportedName, "GoldenClient") << "self-reported names are sanitised hints";
    EXPECT_EQ(Session.GetCaller().DisplayName, "client.exe") << "the verified identity is what's shown";
}

TEST(McpCore, RateAndConcurrencyLimitsPerConnection) {
    ToolRegistry Registry;
    RegisterTestTools(Registry);
    TaskPool Pool(2);
    Collector Out;
    McpServerConfig Config = TestConfig();
    Config.Limits.RequestBurst = 6;
    Config.Limits.RequestsPerSecond = 0.001;
    Config.Limits.MaxInFlight = 2;
    McpSession Session(Config, Registry, {}, {}, Pool, AiCaller{"c", "c"}, Out.Sink());
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})");
    ASSERT_TRUE(Out.Next());
    for (int I = 1; I <= 3; ++I) {
        Session.HandleMessage(std::format(R"({{"jsonrpc":"2.0","id":{},"method":"tools/call","params":{{"name":"block_until_cancelled"}}}})", I));
    }
    const Json Third = Json::parse(*Out.Next());
    EXPECT_EQ(Third["id"], 3);
    EXPECT_EQ(Third["error"]["code"], McpErrors::LimitExceeded) << "only two calls may run at once";
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":9,"method":"tools/list"})");
    ASSERT_TRUE(Out.Next());
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":10,"method":"tools/list"})");
    ASSERT_TRUE(Out.Next());
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":11,"method":"tools/list"})");
    const Json Limited = Json::parse(*Out.Next());
    EXPECT_EQ(Limited["error"]["code"], McpErrors::LimitExceeded) << "burst of 6 used up";
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":12,"method":"ping"})");
    EXPECT_TRUE(Json::parse(*Out.Next()).contains("result")) << "ping is never rate limited";
    Session.CancelAll();
    Session.WaitIdle();
    EXPECT_TRUE(Out.Empty()) << "cancelled calls send nothing";
}

TEST(McpCore, OversizeAndDeepMessagesAreRejected) {
    ToolRegistry Registry;
    TaskPool Pool(1);
    Collector Out;
    McpSession Session(TestConfig(), Registry, {}, {}, Pool, AiCaller{}, Out.Sink());
    Session.HandleMessage(std::string(1024 * 1024 + 1, ' '));
    EXPECT_EQ(Json::parse(*Out.Next())["error"]["code"], McpErrors::InvalidRequest);
    Session.HandleMessage(std::string(65, '[') + std::string(65, ']'));
    EXPECT_EQ(Json::parse(*Out.Next())["error"]["code"], McpErrors::ParseError);
}

// ADR-0236: value("jsonrpc", "") threw on a number; the catch answered -32602, or nothing
// without a readable id. JSON-RPC 2.0: -32600 Invalid Request, with the id when it can be read.
TEST(McpCore, ANonStringJsonrpcIsInvalidRequestWithTheIdWhenReadable) {
    ToolRegistry Registry;
    TaskPool Pool(1);
    Collector Out;
    McpSession Session(TestConfig(), Registry, {}, {}, Pool, AiCaller{}, Out.Sink());
    const auto Expect = [&](const std::string& Message, const Json& Id) {
        Session.HandleMessage(Message);
        const std::optional<std::string> Got = Out.Next();
        ASSERT_TRUE(Got) << "no reply to " << Message;
        const Json Reply = Json::parse(*Got);
        EXPECT_EQ(Reply["jsonrpc"], "2.0");
        EXPECT_EQ(Reply["error"]["code"], McpErrors::InvalidRequest) << Message;
        EXPECT_EQ(Reply["id"], Id) << Message;
    };
    Expect(R"({"jsonrpc":2.0,"id":5,"method":"ping"})", 5);
    Expect(R"({"jsonrpc":2,"id":"abc","method":"initialize","params":{"protocolVersion":"2025-11-25"}})", "abc");
    Expect(R"({"jsonrpc":null,"id":6,"method":"ping"})", 6);
    Expect(R"({"jsonrpc":["2.0"],"id":7,"method":"ping"})", 7);
    Expect(R"({"id":8,"method":"ping"})", 8);
    Expect(R"({"jsonrpc":2,"method":"ping"})", nullptr);
    Expect(R"({"jsonrpc":2,"id":{"x":1},"method":"ping"})", nullptr); // an unusable id reads as null
    Expect(R"({"jsonrpc":2,"id":1.5,"method":"ping"})", nullptr);
    Session.HandleMessage(R"({"jsonrpc":"2.0","id":9,"method":"ping"})");
    EXPECT_TRUE(Json::parse(*Out.Next()).contains("result")) << "the session still works";
}

// Deterministic mutation fuzzing of the JSON-RPC framing (the libFuzzer target is the same entry
// point, see docs/TESTING.md). Invariants: never crashes or throws, every reply is valid JSON-RPC.
TEST(McpCore, FuzzFramingNeverCrashesAndAlwaysAnswersWellFormed) {
    ToolRegistry Registry;
    RegisterTestTools(Registry);
    TaskPool Pool(2);
    Collector Out;
    McpServerConfig Config = TestConfig();
    Config.Limits.RequestBurst = 1e9;
    Config.Limits.RequestsPerSecond = 1e9;
    McpSession Session(Config, Registry, TestPrompts(), TestResources(), Pool, AiCaller{}, Out.Sink());
    const std::vector<std::string> Seeds = {
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"x"}}})",
        R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"echo","arguments":{"word":"ok"}}})",
        R"({"jsonrpc":"2.0","id":"s","method":"tools/list","params":{"cursor":"urc1.1"}})",
        R"({"jsonrpc":"2.0","id":3,"method":"prompts/get","params":{"name":"greet","arguments":{"who":"me"}}})",
        R"({"jsonrpc":"2.0","id":4,"method":"resources/read","params":{"uri":"test://item/1"}})",
        R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":2}})",
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"slow","_meta":{"progressToken":7}}})",
    };
    const std::string Alphabet = "{}[]\":,0123456789-.eE\\u nulltruefalse\x01\xff\xc3\xa9";
    std::mt19937 Rng(1234);
    for (int I = 0; I < 20'000; ++I) {
        std::string Msg = Seeds[Rng() % Seeds.size()];
        const int Mutations = 1 + static_cast<int>(Rng() % 4);
        for (int M = 0; M < Mutations && !Msg.empty(); ++M) {
            const std::size_t Pos = Rng() % Msg.size();
            switch (Rng() % 4) {
            case 0: Msg[Pos] = Alphabet[Rng() % Alphabet.size()]; break;
            case 1: Msg.erase(Pos, 1 + Rng() % 3); break;
            case 2: Msg.insert(Pos, 1, Alphabet[Rng() % Alphabet.size()]); break;
            case 3: {
                // Two draws in one argument list run in an unspecified order, so the "fixed seed"
                // run would differ between compilers: draw them in sequence.
                const std::size_t From = Rng() % Msg.size();
                const std::size_t Length = Rng() % 16;
                Msg.insert(Pos, Msg.substr(From, Length));
                break;
            }
            }
        }
        Session.HandleMessage(Msg);
        if (I % 64 == 0) {
            Session.CancelAll();
            Session.WaitIdle();
            while (!Out.Empty()) {
                const std::string Line = *Out.Next();
                const Json Reply = Json::parse(Line, nullptr, false);
                ASSERT_FALSE(Reply.is_discarded()) << Line;
                ASSERT_EQ(Reply.value("jsonrpc", ""), "2.0") << Line;
                ASSERT_TRUE(Reply.contains("result") || Reply.contains("error") || Reply.contains("method")) << Line;
            }
        }
    }
    Session.CancelAll();
    Session.WaitIdle();
}

// --- ToolRegistry ---

TEST(ToolRegistry, RejectsBadNamesDuplicatesAndOutputThatBreaksItsSchema) {
    ToolRegistry Registry;
    const Json In = Json::parse(R"({"type":"object","additionalProperties":false})");
    const Json OutSchema = Json::parse(R"({"type":"object","properties":{"n":{"type":"integer"}},"required":["n"]})");
    const auto Handler = [](const Json&, const ToolCallContext&) -> Result<ToolResult> {
        ToolResult R;
        R.Structured = {{"n", "not an integer"}};
        return R;
    };
    EXPECT_FALSE(Registry.Register({"Bad-Name", "", "", In, OutSchema, {}, ToolKind::Read, Handler}));
    ASSERT_TRUE(Registry.Register({"lies", "", "", In, OutSchema, {}, ToolKind::Read, Handler}));
    EXPECT_FALSE(Registry.Register({"lies", "", "", In, OutSchema, {}, ToolKind::Read, Handler}));
    auto R = Registry.Call("lies", Json::object(), {});
    ASSERT_TRUE(R);
    EXPECT_TRUE(R->bIsError) << "unvalidated output never leaves the registry";
    auto Extra = Registry.Call("lies", Json{{"sneaky", 1}}, {});
    ASSERT_TRUE(Extra);
    EXPECT_TRUE(Extra->bIsError) << "additionalProperties:false holds";
    EXPECT_FALSE(Registry.Call("missing", {}, {}));
}

TEST(ToolRegistry, CapsResultSize) {
    ToolRegistry Registry;
    ASSERT_TRUE(Registry.Register({"big", "", "", Json::parse(R"({"type":"object"})"), Json::parse(R"({"type":"object"})"), {}, ToolKind::Read,
                                   [](const Json&, const ToolCallContext&) -> Result<ToolResult> {
                                       ToolResult R;
                                       R.Structured = {{"blob", std::string(9000, 'x')}};
                                       return R;
                                   }}));
    auto R = Registry.Call("big", {}, {});
    ASSERT_TRUE(R);
    EXPECT_TRUE(R->bIsError);
}

// --- OutputSanitizer ---

TEST(OutputSanitizer, StripsInvisibleAndReorderingCharactersAndCaps) {
    using Mcp::SanitizeText;
    EXPECT_EQ(SanitizeText("Hello\nWorld\t\t!"), "Hello World !");
    EXPECT_EQ(SanitizeText("a\xE2\x80\xAE" "evil" "\xE2\x80\xAC" "b"), "aevilb") << "bidi override";
    EXPECT_EQ(SanitizeText("zero\xE2\x80\x8B" "width\xEF\xBB\xBF"), "zerowidth");
    EXPECT_EQ(SanitizeText("tag\xF3\xA0\x81\x81\xF3\xA0\x81\x82" "s"), "tags") << "Unicode tag characters (ASCII smuggling)";
    EXPECT_EQ(SanitizeText("\x01\x1b[31mred"), "[31mred") << "escape codes lose their ESC";
    EXPECT_EQ(SanitizeText("bad\xC0\xAFutf8"), "bad\xEF\xBF\xBD\xEF\xBF\xBDutf8") << "overlong encodings become U+FFFD";
    EXPECT_EQ(SanitizeText(std::string(10'000, 'x')), std::string(200, 'x') + "\xE2\x80\xA6");
    EXPECT_EQ(SanitizeText("caf\xC3\xA9 \xF0\x9F\x8E\xB5"), "caf\xC3\xA9 \xF0\x9F\x8E\xB5") << "real text survives";
}

TEST(OutputSanitizer, IdAndQueryChecks) {
    EXPECT_TRUE(Mcp::IsVideoId("dQw4w9WgXcQ"));
    EXPECT_FALSE(Mcp::IsVideoId("dQw4w9WgXc"));
    EXPECT_FALSE(Mcp::IsVideoId("dQw4w9WgXc!"));
    EXPECT_TRUE(Mcp::IsArtistId("UCuAXFkgsw1L7xaCfnd5JJOw"));
    EXPECT_FALSE(Mcp::IsArtistId("VLuAXFkgsw1L7xaCfnd5JJOw"));
    EXPECT_TRUE(Mcp::IsPlainQuery("lofi beats to study to"));
    EXPECT_FALSE(Mcp::IsPlainQuery(""));
    EXPECT_FALSE(Mcp::IsPlainQuery("   "));
    EXPECT_FALSE(Mcp::IsPlainQuery("line\nbreak"));
    EXPECT_FALSE(Mcp::IsPlainQuery("zero\xE2\x80\x8Bwidth"));
    EXPECT_FALSE(Mcp::IsPlainQuery(std::string(101, 'q')));
    EXPECT_TRUE(Mcp::IsPlainQuery(std::string(100, 'q')));
}

// --- ConsentGate ---

namespace {
    /** Records prompts; answers through the gate like the dialog does. */
    class FakePresenter : public IConsentPresenter {
    public:
        void ShowPrompt(const ConsentPrompt& Prompt) override {
            std::scoped_lock Lock(Mutex);
            Shown.push_back(Prompt);
            Cv.notify_all();
        }
        void ClosePrompt(std::uint64_t Id) override {
            std::scoped_lock Lock(Mutex);
            Closed.push_back(Id);
        }
        void OnClientSuspended(const AiCaller& Caller) override {
            std::scoped_lock Lock(Mutex);
            SuspendedClients.push_back(Caller.ClientId);
        }
        ConsentPrompt WaitShown(std::size_t Count) {
            std::unique_lock Lock(Mutex);
            Cv.wait(Lock, [&] { return Shown.size() >= Count; });
            return Shown[Count - 1];
        }
        std::mutex Mutex;
        std::condition_variable Cv;
        std::vector<ConsentPrompt> Shown;
        std::vector<std::uint64_t> Closed;
        std::vector<std::string> SuspendedClients;
    };

    /** A steppable clock for the gate. */
    struct FakeClock {
        std::atomic<std::int64_t> Ms{0};
        ConsentGate::NowFunction Fn() {
            return [this] { return ConsentGate::Clock::time_point(std::chrono::milliseconds(Ms.load())); };
        }
    };

    struct FixedJam : IJamRoleSource {
        JamRole Role = JamRole::None;
        JamRole GetJamRole() const override { return Role; }
    };

    WriteProposal AddTracks(int Count) {
        WriteProposal P;
        P.ToolName = "queue_add";
        P.Summary = "Add songs";
        P.BudgetUnits = Count;
        return P;
    }

    const AiCaller Client{"client-1", "claude.exe", "C:\\x\\claude.exe", "unsigned"};
} // namespace

TEST(ConsentGate, AllowIsLockedFor700msAndDenyIsAlwaysAccepted) {
    FakeClock Clock;
    ConsentGate Gate({}, nullptr, Clock.Fn());
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    std::future<ConsentOutcome> Outcome = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(3), {}); });
    const ConsentPrompt P = Ui.WaitShown(1);
    EXPECT_TRUE(P.bGrantOffered);
    EXPECT_EQ(P.ButtonLock, std::chrono::milliseconds(700));
    std::this_thread::sleep_for(std::chrono::milliseconds(20)); // let the gate stamp ShownAt
    Clock.Ms = 699;
    auto Early = Gate.Resolve(P.PromptId, ConsentChoice::AllowOnce);
    ASSERT_FALSE(Early);
    EXPECT_EQ(Early.error().Code, ErrorCode::InvalidState);
    Clock.Ms = 700;
    ASSERT_TRUE(Gate.Resolve(P.PromptId, ConsentChoice::AllowOnce));
    EXPECT_EQ(Outcome.get().Verdict, ConsentVerdict::AllowedOnce);

    std::future<ConsentOutcome> Second = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(3), {}); });
    const ConsentPrompt P2 = Ui.WaitShown(2);
    ASSERT_TRUE(Gate.Resolve(P2.PromptId, ConsentChoice::Deny)) << "deny needs no wait";
    EXPECT_EQ(Second.get().Verdict, ConsentVerdict::Denied);
}

TEST(ConsentGate, TimeoutDeniesAndThreeDenialsSuspend) {
    FakeClock Clock;
    ConsentGateConfig Config;
    Config.PromptTimeout = std::chrono::milliseconds(1000);
    ConsentGate Gate(Config, nullptr, Clock.Fn());
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    for (int I = 1; I <= 3; ++I) {
        std::future<ConsentOutcome> Outcome = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(1), {}); });
        Ui.WaitShown(static_cast<std::size_t>(I));
        Clock.Ms += 1001;
        EXPECT_EQ(Outcome.get().Verdict, ConsentVerdict::TimedOut);
    }
    EXPECT_TRUE(Gate.IsClientSuspended("client-1"));
    EXPECT_EQ(Ui.SuspendedClients.size(), 1u);
    const ConsentOutcome Blocked = Gate.RequestWrite(Client, AddTracks(1), {});
    EXPECT_EQ(Blocked.Verdict, ConsentVerdict::Refused);
    EXPECT_EQ(Ui.Shown.size(), 3u) << "a suspended client can't raise prompts";
    Gate.Reinstate("client-1");
    EXPECT_FALSE(Gate.IsClientBlocked("client-1"));
}

TEST(ConsentGate, OnePendingPromptPerClient) {
    ConsentGate Gate;
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    std::stop_source Stop;
    std::future<ConsentOutcome> First = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(1), Stop.get_token()); });
    Ui.WaitShown(1);
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(1), {}).Verdict, ConsentVerdict::Refused);
    Stop.request_stop();
    EXPECT_EQ(First.get().Verdict, ConsentVerdict::Cancelled);
}

TEST(ConsentGate, GrantsHaveARollingBudgetAndAreNeverOfferedForReplace) {
    FakeClock Clock;
    ConsentGate Gate({}, nullptr, Clock.Fn());
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    std::future<ConsentOutcome> First = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(10), {}); });
    const ConsentPrompt P = Ui.WaitShown(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Clock.Ms = 800;
    ASSERT_TRUE(Gate.Resolve(P.PromptId, ConsentChoice::AllowWithGrant));
    EXPECT_TRUE(First.get().bAllowed);
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(20), {}).Verdict, ConsentVerdict::AllowedByGrant) << "10 + 20 = 30, inside the budget";
    ASSERT_EQ(Gate.ListGrants().size(), 1u);
    EXPECT_EQ(Gate.ListGrants()[0].UsedUnits, 30);

    // Budget spent: the next one prompts again.
    std::future<ConsentOutcome> Over = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(1), {}); });
    const ConsentPrompt P2 = Ui.WaitShown(2);
    ASSERT_TRUE(Gate.Resolve(P2.PromptId, ConsentChoice::Deny));
    EXPECT_EQ(Over.get().Verdict, ConsentVerdict::Denied);
    // After the window rolls, the grant covers again.
    Clock.Ms += 15 * 60 * 1000;
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(5), {}).Verdict, ConsentVerdict::AllowedByGrant);

    // queue_replace: no grant offered, and a grant can't be forced.
    WriteProposal Replace;
    Replace.ToolName = "queue_replace";
    Replace.bReplacesOrEmptiesQueue = true;
    std::future<ConsentOutcome> R = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, Replace, {}); });
    const ConsentPrompt P3 = Ui.WaitShown(3);
    EXPECT_FALSE(P3.bGrantOffered);
    Clock.Ms += 1000;
    auto Forced = Gate.Resolve(P3.PromptId, ConsentChoice::AllowWithGrant);
    ASSERT_FALSE(Forced);
    EXPECT_EQ(Forced.error().Code, ErrorCode::InvalidArgument);
    ASSERT_TRUE(Gate.Resolve(P3.PromptId, ConsentChoice::AllowOnce));
    EXPECT_EQ(R.get().Verdict, ConsentVerdict::AllowedOnce);
    for (const ConsentGrant& G : Gate.ListGrants()) {
        EXPECT_NE(G.ToolName, "queue_replace");
    }
    // A queue_add that empties the queue isn't covered by the grant either.
    WriteProposal Emptying = AddTracks(1);
    Emptying.bReplacesOrEmptiesQueue = true;
    std::future<ConsentOutcome> E = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, Emptying, {}); });
    EXPECT_FALSE(Ui.WaitShown(4).bGrantOffered);
    ASSERT_TRUE(Gate.Resolve(Ui.WaitShown(4).PromptId, ConsentChoice::Deny));
    E.get();
}

TEST(ConsentGate, JamGuestsAreRefusedAndHostsAlwaysPromptWithAWarning) {
    FixedJam Jam;
    FakeClock Clock;
    ConsentGate Gate({}, &Jam, Clock.Fn());
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    Jam.Role = JamRole::Guest;
    WriteProposal Play;
    Play.ToolName = "playback_control";
    EXPECT_EQ(Gate.RequestWrite(Client, Play, {}).Verdict, ConsentVerdict::Refused);
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(1), {}).Verdict, ConsentVerdict::Refused);
    EXPECT_TRUE(Ui.Shown.empty());
    Jam.Role = JamRole::Host;
    std::future<ConsentOutcome> Host = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(1), {}); });
    const ConsentPrompt P = Ui.WaitShown(1);
    EXPECT_TRUE(P.bJamHostWarning);
    EXPECT_FALSE(P.bGrantOffered) << "no session grants while hosting a Jam";
    ASSERT_TRUE(Gate.Resolve(P.PromptId, ConsentChoice::Deny));
    Host.get();
}

TEST(ConsentGate, DisconnectAllCancelsPendingAndRevokesGrants) {
    FakeClock Clock;
    ConsentGate Gate({}, nullptr, Clock.Fn());
    FakePresenter Ui;
    Gate.SetPresenter(&Ui);
    std::future<ConsentOutcome> Pending = std::async(std::launch::async, [&] { return Gate.RequestWrite(Client, AddTracks(1), {}); });
    Ui.WaitShown(1);
    Gate.SetAiEnabled(false);
    EXPECT_EQ(Pending.get().Verdict, ConsentVerdict::Cancelled);
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(1), {}).Verdict, ConsentVerdict::Refused);
    Gate.SetAiEnabled(true);
    Gate.SetClientEnabled("client-1", false);
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(1), {}).Verdict, ConsentVerdict::Refused);
    EXPECT_TRUE(Gate.IsClientBlocked("client-1"));
}

TEST(ConsentGate, NoPresenterMeansNoWrite) {
    ConsentGate Gate;
    EXPECT_EQ(Gate.RequestWrite(Client, AddTracks(1), {}).Verdict, ConsentVerdict::Refused);
}
