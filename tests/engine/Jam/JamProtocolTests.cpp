#include <gtest/gtest.h>

#include <chrono>
#include <fstream>
#include <string>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamProtocol.h"
#include "engine/Public/Jam/JamRoom.h"

using namespace unsignedhx;

namespace {
    nlohmann::json LoadExample(const char* Name) {
        std::ifstream In(std::string(YTM_JAM_PROTOCOL_DIR) + "/examples/" + Name, std::ios::binary);
        const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
        return nlohmann::json::parse(Text);
    }

    nlohmann::json Frame(const std::string& Type, std::uint64_t Seq, nlohmann::json Payload) {
        return {{"type", Type}, {"seq", Seq}, {"ts", 1795725546900}, {"payload", std::move(Payload)}};
    }

    nlohmann::json Item(const std::string& Id, const std::string& Video = "dQw4w9WgXcQ") {
        return {{"item_id", Id},
                {"added_by", "abcdefghijklmnopqrstuv"},
                {"added_at_ms", 1},
                {"track", {{"video_id", Video}, {"title", "Song"}, {"artist", "Artist"}, {"duration_ms", 213000}}}};
    }

    nlohmann::json Room() {
        return {{"session_id", "AAAAAAAAAAAAAAAAAAAAAA"},
                {"name", "Room"},
                {"host_id", "abcdefghijklmnopqrstuv"},
                {"participants", nlohmann::json::array({{{"participant_id", "abcdefghijklmnopqrstuv"}, {"display_name", "Ada"}, {"joined_at_ms", 5}}})},
                {"now_playing", Item("q1")},
                {"queue", nlohmann::json::array({Item("q2"), Item("q3")})},
                {"playback", {{"status", "playing"}, {"item_id", "q1"}, {"pos_ms", 0}, {"at_server_ms", 1000}}},
                {"recent_chat", nlohmann::json::array()},
                {"created_at_ms", 1}};
    }
} // namespace

TEST(JamProtocol, EveryServerExampleValidates) {
    const nlohmann::json Examples = LoadExample("server-valid.json");
    ASSERT_TRUE(Examples.is_array());
    ASSERT_GE(Examples.size(), 8u);
    for (const nlohmann::json& E : Examples) {
        Result<JamServerFrame> F = JamProtocol::ParseServerFrame(E.dump());
        EXPECT_TRUE(F) << E["type"] << ": " << (F ? "" : F.error().Message);
    }
}

TEST(JamProtocol, ClientExamplesPassAndInvalidOnesFailTheOutboundCheck) {
    for (const nlohmann::json& E : LoadExample("client-valid.json")) {
        Result<void> V = JamProtocol::ValidateClientFrame(E);
        EXPECT_TRUE(V) << E["type"] << ": " << (V ? "" : V.error().Message);
    }
    for (const nlohmann::json& E : LoadExample("client-invalid.json")) {
        EXPECT_FALSE(JamProtocol::ValidateClientFrame(E["frame"])) << E["why"];
    }
}

TEST(JamProtocol, HostileServerFramesAreRejected) {
    // Unknown type, extra keys, wrong shapes, oversize, deep nesting, not JSON.
    EXPECT_EQ(JamProtocol::ParseServerFrame(Frame("eval", 1, nlohmann::json::object()).dump()).error().Code, ErrorCode::NotFound);
    nlohmann::json Extra = Frame("ack", 1, {{"re_seq", 1}});
    Extra["admin"] = true;
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Extra.dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("ack", 1, {{"re_seq", 1}, {"x", 1}}).dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("chat_message", 1, {{"message", {{"message_id", "m1"}, {"participant_id", "abcdefghijklmnopqrstuv"},
                                                                                       {"display_name", "A"}, {"text", std::string(501, 'x')}, {"sent_at_ms", 1}}}})
                                                   .dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("reaction_burst", 1, {{"window_ms", 250}, {"reactions", {{{"emoji", "<b>"}, {"count", 1}, {"from", nlohmann::json::array()}}}}})
                                                   .dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("state_delta", 1, {{"op", "queue_add"}, {"index", 0}, {"item", {{"item_id", "evil"}}}}).dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(std::string(JamProtocol::MaxInboundFrameBytes + 1, ' ')));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(std::string(100, '[') + std::string(100, ']')));
    EXPECT_FALSE(JamProtocol::ParseServerFrame("{not json"));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(R"({"type":"ack","seq":-1,"ts":0,"payload":{"re_seq":1}})"));
    // valijson runs `pattern` through std::regex: a huge string in an id field must fail fast, not
    // recurse per character (M10-41). The frame cap bounds it at 1 MiB; the patterns are bounded.
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame(std::string(600'000, 'a'), 1, {{"re_seq", 1}}).dump()));
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("state_delta", 1, {{"op", "queue_remove"}, {"item_id", "q" + std::string(900'000, '1')}}).dump()));
    EXPECT_LT(std::chrono::steady_clock::now() - Start, std::chrono::seconds(5));
    // Images off the allowlist shape (too short) and a participant with a bad id.
    EXPECT_FALSE(JamProtocol::ParseServerFrame(Frame("participant_joined", 1, {{"participant", {{"participant_id", "x"}, {"display_name", "A"}, {"joined_at_ms", 1}}}}).dump()));
}

TEST(JamProtocol, ReactionSetMatchesTheSchema) {
    for (const std::string& Emoji : JamReactionEmoji()) {
        EXPECT_TRUE(JamProtocol::Validate("common", "ReactionEmoji", Emoji)) << Emoji;
    }
    EXPECT_EQ(JamReactionEmoji().size(), 12u);
    EXPECT_FALSE(JamProtocol::Validate("common", "ReactionEmoji", "x"));
}

TEST(JamProtocol, BuildClientFrameValidatesOutbound) {
    Result<std::string> Ok = JamProtocol::BuildClientFrame("chat", {{"text", "hi"}}, 3, 1000);
    ASSERT_TRUE(Ok);
    const nlohmann::json Parsed = nlohmann::json::parse(*Ok);
    EXPECT_EQ(Parsed["type"], "chat");
    EXPECT_EQ(Parsed["seq"], 3);
    EXPECT_FALSE(JamProtocol::BuildClientFrame("chat", {{"text", ""}}, 1, 0));
    EXPECT_FALSE(JamProtocol::BuildClientFrame("chat", {{"text", std::string(501, 'a')}}, 1, 0));
    EXPECT_FALSE(JamProtocol::BuildClientFrame("admin", nlohmann::json::object(), 1, 0));
    EXPECT_FALSE(JamProtocol::BuildClientFrame("reaction", {{"emoji", "<script>"}}, 1, 0));
    EXPECT_TRUE(JamProtocol::BuildClientFrame("reaction", {{"emoji", JamReactionEmoji()[0]}}, 1, 0));
}

TEST(JamProtocol, DecodesARoomSnapshot) {
    Result<JamServerFrame> F = JamProtocol::ParseServerFrame(Frame("state_snapshot", 4, {{"room", Room()}}).dump());
    ASSERT_TRUE(F) << F.error().Message;
    const JamRoomState R = JamProtocol::DecodeRoom(F->Payload["room"]);
    EXPECT_EQ(R.HostId, "abcdefghijklmnopqrstuv");
    ASSERT_TRUE(R.NowPlaying);
    EXPECT_EQ(R.NowPlaying->Track.DurationMs, 213000);
    EXPECT_EQ(R.Queue.size(), 2u);
    EXPECT_EQ(R.Playback.Status, JamPlaybackStatus::Playing);
    EXPECT_EQ(R.Playback.PositionAt(1500, 213000), 500);
    EXPECT_EQ(R.Playback.PositionAt(500, 213000), 0); // scheduled start not reached
    EXPECT_EQ(R.Playback.PositionAt(1'000'000, 213000), 213000);
}

TEST(JamRoom, AppliesDeltasAndDetectsDivergence) {
    JamRoomState R = JamProtocol::DecodeRoom(Room());
    EXPECT_TRUE(JamRoom::ApplyDelta(R, {{"op", "queue_add"}, {"index", 0}, {"item", Item("q4")}}));
    ASSERT_EQ(R.Queue.size(), 3u);
    EXPECT_EQ(R.Queue[0].ItemId, "q4");
    EXPECT_TRUE(JamRoom::ApplyDelta(R, {{"op", "queue_move"}, {"item_id", "q4"}, {"to_index", 9}}));
    EXPECT_EQ(R.Queue.back().ItemId, "q4");
    EXPECT_TRUE(JamRoom::ApplyDelta(R, {{"op", "queue_remove"}, {"item_id", "q2"}}));
    EXPECT_EQ(R.Queue.size(), 2u);
    EXPECT_FALSE(JamRoom::ApplyDelta(R, {{"op", "queue_remove"}, {"item_id", "q99"}}));
    EXPECT_FALSE(JamRoom::ApplyDelta(R, {{"op", "queue_add"}, {"index", 50}, {"item", Item("q5")}}));
    EXPECT_TRUE(JamRoom::ApplyDelta(R, {{"op", "now_playing"}, {"now_playing", nullptr},
                                        {"playback", {{"status", "stopped"}, {"item_id", nullptr}, {"pos_ms", 0}, {"at_server_ms", 2}}}}));
    EXPECT_FALSE(R.NowPlaying);
    EXPECT_EQ(R.Playback.Status, JamPlaybackStatus::Stopped);

    JamRoom::ApplyJoined(R, {{"participant", {{"participant_id", "bbbbbbbbbbbbbbbbbbbbbb"}, {"display_name", "Bo"}, {"joined_at_ms", 9}}}});
    JamRoom::ApplyJoined(R, {{"participant", {{"participant_id", "bbbbbbbbbbbbbbbbbbbbbb"}, {"display_name", "Bo2"}, {"joined_at_ms", 9}}}});
    EXPECT_EQ(R.Participants.size(), 2u);
    JamRoom::ApplyHostChanged(R, {{"host_id", "bbbbbbbbbbbbbbbbbbbbbb"}, {"previous_host_id", nullptr}, {"reason", "transfer"}});
    EXPECT_EQ(R.HostId, "bbbbbbbbbbbbbbbbbbbbbb");
    JamRoom::ApplyLeft(R, {{"participant_id", "bbbbbbbbbbbbbbbbbbbbbb"}, {"reason", "kicked"}});
    EXPECT_EQ(R.Participants.size(), 1u);
    for (int I = 0; I < 60; ++I) {
        JamRoom::ApplyChat(R, {{"message", {{"message_id", "m" + std::to_string(I)}, {"participant_id", "abcdefghijklmnopqrstuv"}, {"display_name", "A"},
                                            {"text", "hi"}, {"sent_at_ms", I}}}});
    }
    EXPECT_EQ(R.RecentChat.size(), JamRoom::MaxChat);
    EXPECT_EQ(R.RecentChat.front().MessageId, "m10");
}

TEST(JamLink, ServerUrlRules) {
    Result<JamServerAddress> A = JamLink::ParseServerUrl("wss://jam.example.org");
    ASSERT_TRUE(A);
    EXPECT_EQ(A->HttpUrl("/v1/rooms"), "https://jam.example.org/v1/rooms");
    EXPECT_EQ(A->WebSocketUrl("/x"), "wss://jam.example.org/x");
    Result<JamServerAddress> B = JamLink::ParseServerUrl("  HTTPS://Jam.Example.org:8443/jam/  ");
    ASSERT_TRUE(B);
    EXPECT_EQ(B->HttpUrl("/meta"), "https://jam.example.org:8443/jam/meta");
    Result<JamServerAddress> Local = JamLink::ParseServerUrl("ws://127.0.0.1:8787");
    ASSERT_TRUE(Local);
    EXPECT_EQ(Local->WebSocketUrl("/a"), "ws://127.0.0.1:8787/a");
    EXPECT_TRUE(JamLink::ParseServerUrl("http://localhost:1"));
    EXPECT_TRUE(JamLink::ParseServerUrl("http://[::1]:9"));

    EXPECT_FALSE(JamLink::ParseServerUrl(""));
    EXPECT_FALSE(JamLink::ParseServerUrl("http://jam.example.org"));   // plain http off loopback
    EXPECT_FALSE(JamLink::ParseServerUrl("ws://192.168.1.2:8787"));
    EXPECT_FALSE(JamLink::ParseServerUrl("ftp://jam.example.org"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://user:pw@jam.example.org"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://jam.example.org/?x=1"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://jam.example.org/#f"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://jam.example.org:99999"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://jam_bad.example.org"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://jam.example.org/../x"));
    EXPECT_FALSE(JamLink::ParseServerUrl("https://localhost.evil.com:80@x"));
}

TEST(JamLink, JoinInputAndShareLinks) {
    const std::string Token = "2flzG2b_lvlpJcFGnwALMA";
    EXPECT_EQ(JamLink::BuildShareLink(Token), "unrecorded://jam/" + Token);
    EXPECT_EQ(*JamLink::ParseJoinInput(" unrecorded://jam/" + Token + "/ \n"), Token);
    EXPECT_EQ(*JamLink::ParseJoinInput(Token), Token);
    EXPECT_FALSE(JamLink::ParseJoinInput("unrecorded://jam/short"));
    EXPECT_FALSE(JamLink::ParseJoinInput("https://evil.example/" + Token));
    EXPECT_TRUE(JamLink::IsSafeWsPath("/v1/rooms/AAAAAAAAAAAAAAAAAAAAAA/ws"));
    EXPECT_FALSE(JamLink::IsSafeWsPath("/v1/rooms/AAAAAAAAAAAAAAAAAAAAAA/../../ws"));
    EXPECT_FALSE(JamLink::IsSafeWsPath("//evil.example/v1/rooms/AAAAAAAAAAAAAAAAAAAAAA/ws"));
}
