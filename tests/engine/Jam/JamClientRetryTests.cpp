// ADR-0239: after an `internal` error the client sends a command again only when applying it twice
// ends in the same state, at most MaxCommandRetries times; anything else is reported, never re-sent.
// A scripted in-memory server plays the room (no sockets, no Jam server process).
#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Jam/JamIdentity.h"

using namespace unsignedhx;

namespace {
    constexpr const char* SessionId = "AAAAAAAAAAAAAAAAAAAAAA";
    constexpr const char* SelfId = "BBBBBBBBBBBBBBBBBBBBBB";
    constexpr std::int64_t Now = 1'795'725'546'855;

    /** The server's side of the socket: what the client sent, and a script that answers it. */
    struct Room {
        std::mutex M;
        std::condition_variable Cv;
        std::deque<std::string> ToClient;
        bool bAborted = false;
        std::vector<nlohmann::json> FromClient;
        /** Answers one client frame (called on the client's thread). */
        std::function<void(Room&, const nlohmann::json&)> Script;

        void Push(const std::string& Type, const nlohmann::json& Payload, const std::int64_t Seq = 0) {
            {
                std::scoped_lock Lock(M);
                ToClient.push_back(nlohmann::json{{"type", Type}, {"seq", Seq}, {"ts", Now}, {"payload", Payload}}.dump());
            }
            Cv.notify_all();
        }
        std::vector<nlohmann::json> Sent(const std::string& Type) {
            std::scoped_lock Lock(M);
            std::vector<nlohmann::json> Out;
            for (const nlohmann::json& F : FromClient) {
                if (F["type"] == Type) {
                    Out.push_back(F);
                }
            }
            return Out;
        }
    };

    class ScriptedSocket final : public IJamWebSocket {
    public:
        explicit ScriptedSocket(std::shared_ptr<Room> InRoom) : R(std::move(InRoom)) {}
        Result<void> SendText(const std::string_view Text) override {
            const nlohmann::json Frame = nlohmann::json::parse(Text);
            {
                std::scoped_lock Lock(R->M);
                R->FromClient.push_back(Frame);
            }
            if (R->Script) {
                R->Script(*R, Frame);
            }
            return {};
        }
        Result<JamWsMessage> Receive(std::size_t) override {
            std::unique_lock Lock(R->M);
            R->Cv.wait(Lock, [&] { return !R->ToClient.empty() || R->bAborted; });
            if (R->ToClient.empty()) {
                return JamWsMessage{.bClosed = true, .CloseCode = 1006, .Text = {}};
            }
            JamWsMessage Out{.bClosed = false, .CloseCode = 0, .Text = R->ToClient.front()};
            R->ToClient.pop_front();
            return Out;
        }
        void Close(std::uint16_t) override {}
        void Abort() override {
            {
                std::scoped_lock Lock(R->M);
                R->bAborted = true;
            }
            R->Cv.notify_all();
        }

    private:
        std::shared_ptr<Room> R;
    };

    class ScriptedTransport final : public IJamTransport {
    public:
        std::shared_ptr<Room> R = std::make_shared<Room>();
        Result<JamHttpResponse> Request(std::string_view, const std::string&, const std::string&, std::chrono::milliseconds) override {
            const nlohmann::json Body = {{"session_id", SessionId},
                                         {"join_token", "CCCCCCCCCCCCCCCCCCCCCC"},
                                         {"host_token", std::string(43, 'D')},
                                         {"ws_path", std::string("/v1/rooms/") + SessionId + "/ws"},
                                         {"join_path", "/v1/join/CCCCCCCCCCCCCCCCCCCCCC"},
                                         {"idle_ttl_ms", 60000}};
            return JamHttpResponse{.Status = 201, .Body = Body.dump(), .TlsCertSha256 = {}};
        }
        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string&, std::chrono::milliseconds) override {
            R->Push("challenge", {{"nonce", std::string(43, 'E')}, {"protocol", 1}, {"server_time_ms", Now}});
            return std::unique_ptr<IJamWebSocket>(std::make_unique<ScriptedSocket>(R));
        }
    };

    /** The empty room, as a snapshot at Seq. */
    void PushSnapshot(Room& R, const std::int64_t Seq = 0) {
        R.Push("state_snapshot",
               {{"room",
                 {{"session_id", SessionId},
                  {"name", "Jam"},
                  {"host_id", SelfId},
                  {"participants", nlohmann::json::array({{{"participant_id", SelfId}, {"display_name", "Host"}, {"joined_at_ms", Now}}})},
                  {"now_playing", nullptr},
                  {"queue", nlohmann::json::array()},
                  {"playback", {{"status", "stopped"}, {"item_id", nullptr}, {"pos_ms", 0}, {"at_server_ms", Now}}},
                  {"recent_chat", nlohmann::json::array()},
                  {"created_at_ms", Now}}}},
               Seq);
    }

    /** The welcome (as host) and the snapshot that answer hello. */
    void AnswerHello(Room& R) {
        const nlohmann::json Limits = {{"queue_max", 200},          {"chat_backfill", 50},       {"chat_max_chars", 500}, {"participants_max", 50},
                                       {"max_message_bytes", 16384}, {"reaction_burst", 10},      {"reaction_per_sec", 3}, {"chat_burst", 5},
                                       {"chat_per_sec", 1},          {"failover_grace_ms", 30000}, {"idle_ttl_ms", 60000},  {"transition_lead_ms", 750}};
        R.Push("welcome", {{"session_id", SessionId},
                           {"participant_id", SelfId},
                           {"participant_token", std::string(43, 'F')},
                           {"is_host", true},
                           {"server_time_ms", Now},
                           {"limits", Limits}});
        PushSnapshot(R);
    }

    bool WaitFor(const std::function<bool()>& Condition, const std::chrono::milliseconds Timeout = std::chrono::seconds(5)) {
        const auto Deadline = std::chrono::steady_clock::now() + Timeout;
        while (!Condition()) {
            if (std::chrono::steady_clock::now() > Deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }

    /** A host client live in the scripted room; Answer decides how each command is answered. */
    struct Harness {
        ScriptedTransport Transport;
        std::mutex NoticeMutex;
        std::vector<JamNotice> Notices;
        std::unique_ptr<JamClient> Client;

        explicit Harness(std::function<void(Room&, const nlohmann::json&)> Answer) {
            Transport.R->Script = [Answer = std::move(Answer)](Room& R, const nlohmann::json& F) {
                if (F["type"] == "hello") {
                    AnswerHello(R);
                } else if (F["type"] != "ping") {
                    Answer(R, F);
                }
            };
            JamClientOptions O;
            O.Transport = &Transport;
            O.Identity = std::make_shared<const JamIdentity>(*JamIdentity::CreateEphemeral());
            O.Events.OnNotice = [this](const JamNotice& N) {
                std::scoped_lock Lock(NoticeMutex);
                Notices.push_back(N);
            };
            Client = std::make_unique<JamClient>(std::move(O));
            Client->Create("http://127.0.0.1:9", "Jam");
            EXPECT_TRUE(WaitFor([&] { return Client->GetSnapshot().Connection == JamConnectionState::Connected && Client->GetSnapshot().bIsHost; }));
        }
        ~Harness() { Client.reset(); }
        std::vector<JamNotice> ErrorNotices() {
            std::scoped_lock Lock(NoticeMutex);
            std::vector<JamNotice> Out;
            for (const JamNotice& N : Notices) {
                if (N.Type == JamNotice::Kind::Error) {
                    Out.push_back(N);
                }
            }
            return Out;
        }
    };

    void Internal(Room& R, const nlohmann::json& F) {
        R.Push("error", {{"code", "internal"}, {"message", "try again"}, {"re_seq", F["seq"]}, {"retry_after_ms", 1}});
    }
    void Ack(Room& R, const nlohmann::json& F) { R.Push("ack", {{"re_seq", F["seq"]}}); }
} // namespace

TEST(JamClientRetry, OnlyCommandsThatEndTheSameWhenAppliedTwiceAreRetrySafe) {
    for (const auto& [Type, Payload] : std::vector<std::pair<std::string, nlohmann::json>>{
             {"queue_remove", {{"item_id", "q1"}}},
             {"queue_move", {{"item_id", "q1"}, {"to_index", 0}}},
             {"transfer_host", {{"to_participant_id", SelfId}}},
             {"kick", {{"participant_id", SelfId}}},
             {"playback", {{"action", "play"}}},
             {"playback", {{"action", "pause"}, {"pos_ms", 5}}},
             {"playback", {{"action", "seek"}, {"pos_ms", 5}}},
             {"playback", {{"action", "skip"}, {"from_item_id", "q1"}}},
             {"queue_add", {{"track", nlohmann::json::object()}, {"cmd_id", "abcdefgh12345678"}}},
             {"chat", {{"text", "hi"}, {"cmd_id", "abcdefgh12345678"}}}}) {
        EXPECT_TRUE(JamClient::IsRetrySafe(Type, Payload)) << Type << " " << Payload.dump();
    }
    for (const auto& [Type, Payload] : std::vector<std::pair<std::string, nlohmann::json>>{
             {"queue_add", {{"track", nlohmann::json::object()}}},
             {"chat", {{"text", "hi"}}},
             {"rotate_join_token", nlohmann::json::object()},
             {"playback", {{"action", "skip"}}},
             {"playback", {{"action", 7}}},
             {"playback", nlohmann::json::object()},
             {"reaction", {{"emoji", "x"}}},
             {"playhead", nlohmann::json::object()},
             {"resync", nlohmann::json::object()},
             {"leave", nlohmann::json::object()}}) {
        EXPECT_FALSE(JamClient::IsRetrySafe(Type, Payload)) << Type << " " << Payload.dump();
    }
}

TEST(JamClientRetry, AnIdempotentCommandIsSentAgainAfterInternalUntilAcked) {
    int Failures = 2;
    Harness H([&](Room& R, const nlohmann::json& F) {
        if (F["type"] == "playback" && Failures > 0) {
            --Failures;
            Internal(R, F);
        } else {
            Ack(R, F);
        }
    });
    H.Client->Seek(42'000);
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("playback").size() == 3; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const auto Sent = H.Transport.R->Sent("playback");
    ASSERT_EQ(Sent.size(), 3u) << "one send and two re-sends, then the ack ends it";
    for (const nlohmann::json& F : Sent) {
        EXPECT_EQ(F["payload"], (nlohmann::json{{"action", "seek"}, {"pos_ms", 42'000}}));
    }
    EXPECT_LT(Sent[0]["seq"].get<int>(), Sent[1]["seq"].get<int>()) << "each re-send is a new frame";
    EXPECT_TRUE(H.ErrorNotices().empty());
}

TEST(JamClientRetry, RetriesAreBoundedAndTheUserIsTold) {
    Harness H([](Room& R, const nlohmann::json& F) {
        if (F["type"] == "playback") {
            Internal(R, F);
        } else {
            Ack(R, F);
        }
    });
    H.Client->Pause();
    ASSERT_TRUE(WaitFor([&] { return !H.ErrorNotices().empty(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT_EQ(H.Transport.R->Sent("playback").size(), static_cast<std::size_t>(1 + JamClient::MaxCommandRetries));
    ASSERT_EQ(H.ErrorNotices().size(), 1u);
    EXPECT_NE(H.ErrorNotices()[0].Text.find("didn't go through"), std::string::npos);
}

TEST(JamClientRetry, AQueueAddAndAChatAreResentUnderTheSameCommandId) {
    std::set<std::string> Failed; // the first of each type fails once
    Harness H([&](Room& R, const nlohmann::json& F) {
        const std::string Type = F["type"].get<std::string>();
        if ((Type == "queue_add" || Type == "chat") && Failed.insert(Type).second) {
            Internal(R, F); // it may have been saved: the server dedupes the re-send by cmd_id
        } else {
            Ack(R, F);
        }
    });
    H.Client->AddToQueue(JamTrack{.VideoId = "dQw4w9WgXcQ", .Title = "Song", .Artist = "Artist", .Album = {}, .DurationMs = 1000, .ThumbnailUrl = {}});
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("queue_add").size() == 2; }));
    H.Client->SendChat("hello");
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("chat").size() == 2; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (const char* Type : {"queue_add", "chat"}) {
        const auto Sent = H.Transport.R->Sent(Type);
        ASSERT_EQ(Sent.size(), 2u) << Type;
        ASSERT_TRUE(Sent[0]["payload"].contains("cmd_id")) << Type;
        const std::string Id = Sent[0]["payload"]["cmd_id"].get<std::string>();
        EXPECT_GE(Id.size(), 8u);
        EXPECT_LE(Id.size(), 64u);
        EXPECT_EQ(Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"), std::string::npos);
        EXPECT_EQ(Sent[1]["payload"], Sent[0]["payload"]) << "the re-send is the same command, same cmd_id";
    }
    EXPECT_NE(H.Transport.R->Sent("queue_add")[0]["payload"]["cmd_id"], H.Transport.R->Sent("chat")[0]["payload"]["cmd_id"]);
    EXPECT_TRUE(H.ErrorNotices().empty());
}

TEST(JamClientRetry, AnOldServerThatRefusesCommandIdsGetsCommandsWithoutThem) {
    Harness H([](Room& R, const nlohmann::json& F) {
        if ((F["type"] == "queue_add" || F["type"] == "chat") && F["payload"].contains("cmd_id")) {
            // What a 0.4.0 server answers for a field its schema doesn't know (nothing applied).
            R.Push("error", {{"code", "bad_request"}, {"message", "/payload: unknown property"}, {"re_seq", F["seq"]}});
        } else {
            Ack(R, F);
        }
    });
    H.Client->AddToQueue(JamTrack{.VideoId = "dQw4w9WgXcQ", .Title = "Song", .Artist = "Artist", .Album = {}, .DurationMs = 1000, .ThumbnailUrl = {}});
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("queue_add").size() == 2; }));
    H.Client->SendChat("hello");
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("chat").size() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto Adds = H.Transport.R->Sent("queue_add");
    ASSERT_EQ(Adds.size(), 2u);
    EXPECT_TRUE(Adds[0]["payload"].contains("cmd_id"));
    EXPECT_FALSE(Adds[1]["payload"].contains("cmd_id"));
    EXPECT_EQ(Adds[1]["payload"]["track"], Adds[0]["payload"]["track"]);
    const auto Chats = H.Transport.R->Sent("chat");
    ASSERT_EQ(Chats.size(), 1u) << "once refused, later commands go without cmd_id";
    EXPECT_FALSE(Chats[0]["payload"].contains("cmd_id"));
    EXPECT_TRUE(H.ErrorNotices().empty());
}

TEST(JamClientRetry, AQueueAddWithoutACommandIdIsNeverSentTwiceAfterInternal) {
    Harness H([](Room& R, const nlohmann::json& F) {
        if ((F["type"] == "queue_add" || F["type"] == "chat") && F["payload"].contains("cmd_id")) {
            R.Push("error", {{"code", "bad_request"}, {"message", "/payload: unknown property"}, {"re_seq", F["seq"]}});
        } else if (F["type"] == "queue_add" || F["type"] == "chat") {
            Internal(R, F); // an old server may have saved it: a re-send could add the track twice
        } else {
            Ack(R, F);
        }
    });
    H.Client->AddToQueue(JamTrack{.VideoId = "dQw4w9WgXcQ", .Title = "Song", .Artist = "Artist", .Album = {}, .DurationMs = 1000, .ThumbnailUrl = {}});
    ASSERT_TRUE(WaitFor([&] { return H.ErrorNotices().size() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(H.Transport.R->Sent("queue_add").size(), 2u) << "the cmd_id one, then the plain one, never a third";
    EXPECT_NE(H.ErrorNotices()[0].Text.find("may not have gone through"), std::string::npos);
}

TEST(JamClientRetry, AGenuineBadRequestIsReportedNotResent) {
    Harness H([](Room& R, const nlohmann::json& F) {
        if (F["type"] == "queue_add") {
            R.Push("error", {{"code", "bad_request"}, {"message", "track title is empty"}, {"re_seq", F["seq"]}});
        } else {
            Ack(R, F);
        }
    });
    H.Client->AddToQueue(JamTrack{.VideoId = "dQw4w9WgXcQ", .Title = "Song", .Artist = "Artist", .Album = {}, .DurationMs = 1000, .ThumbnailUrl = {}});
    ASSERT_TRUE(WaitFor([&] { return H.ErrorNotices().size() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(H.Transport.R->Sent("queue_add").size(), 1u);
}

TEST(JamClientRetry, ARefusedResyncIsAskedForAgain) {
    int Failures = 2;
    Harness H([&](Room& R, const nlohmann::json& F) {
        if (F["type"] != "resync") {
            Ack(R, F);
        } else if (Failures > 0) {
            --Failures;
            Internal(R, F); // the server couldn't read the room this time
        } else {
            PushSnapshot(R, 5);
        }
    });
    // A state frame past a gap: the client's copy is stale and it asks for a snapshot.
    H.Transport.R->Push("participant_left", {{"participant_id", "GGGGGGGGGGGGGGGGGGGGGG"}, {"reason", "left"}}, 5);
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("resync").size() == 3; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(H.Transport.R->Sent("resync").size(), 3u) << "two refusals, then the snapshot ends it";
    EXPECT_EQ(H.Client->GetSnapshot().Connection, JamConnectionState::Connected);
}

TEST(JamClientRetry, AReSendRefusedBecauseTheFirstLandedIsNotReported) {
    bool bFirst = true;
    Harness H([&](Room& R, const nlohmann::json& F) {
        if (F["type"] != "queue_remove") {
            Ack(R, F);
        } else if (bFirst) {
            bFirst = false;
            Internal(R, F); // saved, but the answer says otherwise
        } else {
            R.Push("error", {{"code", "not_found"}, {"message", "no such queue item"}, {"re_seq", F["seq"]}});
        }
    });
    H.Client->RemoveFromQueue("q1");
    ASSERT_TRUE(WaitFor([&] { return H.Transport.R->Sent("queue_remove").size() == 2; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_TRUE(H.ErrorNotices().empty()) << "the item is gone, which is what the user asked for";
}
