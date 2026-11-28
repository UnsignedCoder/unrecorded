#include "engine/Public/Connect/ConnectProtocol.h"

#include <algorithm>
#include <array>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Jam/JamProtocol.h"

namespace unsignedhx {

namespace {
    /** CONNECT_SERVER_EVENT_TYPES. */
    constexpr std::array<std::string_view, 16> ServerEvents = {"challenge",  "server_proof", "welcome",     "device_online", "device_offline", "relay",
                                                               "pair_code",  "pair_request", "pair_waiting", "pair_key",     "pair_reveal",    "pair_granted",
                                                               "pair_ended", "ack",          "pong",         "error"};
    /** CONNECT_E2E_KINDS. */
    constexpr std::array<std::string_view, 11> E2eKinds = {"presence",        "command",        "command_result", "queue_request", "queue_state",
                                                           "transfer_request", "transfer_offer", "transfer_ready", "transfer_commit", "transfer_abort",
                                                           "rekey"};

    template <std::size_t N>
    bool Contains(const std::array<std::string_view, N>& Set, const std::string_view Value) {
        return std::find(Set.begin(), Set.end(), Value) != Set.end();
    }

    std::string Cut(const std::string& Text, const std::size_t Max) {
        if (Text.size() <= Max) {
            return Text;
        }
        // Cut on a UTF-8 boundary.
        std::size_t End = Max;
        while (End > 0 && (static_cast<unsigned char>(Text[End]) & 0xC0) == 0x80) {
            --End;
        }
        return Text.substr(0, End);
    }

    /** The image hosts artwork may come from (the phone remote's CSP and the app's image provider allow the same). */
    bool IsAllowedImageUrl(const std::string& Url) {
        constexpr std::string_view Scheme = "https://";
        if (!Url.starts_with(Scheme) || Url.size() > 512) {
            return false;
        }
        const std::size_t HostEnd = Url.find('/', Scheme.size());
        if (HostEnd == std::string::npos) {
            return false;
        }
        const std::string Host = Url.substr(Scheme.size(), HostEnd - Scheme.size());
        for (const char C : Host) {
            if (!((C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' || C == '.')) {
                return false; // no ports, userinfo or upper case tricks
            }
        }
        for (const std::string_view Domain : {std::string_view("ytimg.com"), std::string_view("ggpht.com"), std::string_view("googleusercontent.com")}) {
            if (Host == Domain || (Host.size() > Domain.size() && Host.ends_with(Domain) && Host[Host.size() - Domain.size() - 1] == '.')) {
                return true;
            }
        }
        return false;
    }

    /** A received track, with artwork only from the allowed hosts. */
    JamTrack DecodeTrackSafe(const nlohmann::json& J) {
        JamTrack T = JamProtocol::DecodeTrack(J);
        if (!T.ThumbnailUrl.empty() && !IsAllowedImageUrl(T.ThumbnailUrl)) {
            T.ThumbnailUrl.clear();
        }
        return T;
    }
} // namespace

std::string_view ToWire(const ConnectDeviceType Type) {
    switch (Type) {
        case ConnectDeviceType::Desktop: return "desktop";
        case ConnectDeviceType::Laptop: return "laptop";
        case ConnectDeviceType::Phone: return "phone";
        case ConnectDeviceType::Tablet: return "tablet";
        case ConnectDeviceType::Web: return "web";
    }
    return "desktop";
}

std::string_view ToWire(const ConnectRepeat Repeat) {
    switch (Repeat) {
        case ConnectRepeat::Off: return "off";
        case ConnectRepeat::All: return "all";
        case ConnectRepeat::One: return "one";
    }
    return "off";
}

std::string_view ToWire(const ConnectPlayState State) {
    switch (State) {
        case ConnectPlayState::Idle: return "idle";
        case ConnectPlayState::Loading: return "loading";
        case ConnectPlayState::Playing: return "playing";
        case ConnectPlayState::Paused: return "paused";
    }
    return "idle";
}

ConnectDeviceType DeviceTypeFromWire(const std::string_view Text) {
    if (Text == "laptop") return ConnectDeviceType::Laptop;
    if (Text == "phone") return ConnectDeviceType::Phone;
    if (Text == "tablet") return ConnectDeviceType::Tablet;
    if (Text == "web") return ConnectDeviceType::Web;
    return ConnectDeviceType::Desktop;
}

ConnectRepeat RepeatFromWire(const std::string_view Text) {
    if (Text == "all") return ConnectRepeat::All;
    if (Text == "one") return ConnectRepeat::One;
    return ConnectRepeat::Off;
}

ConnectPlayState PlayStateFromWire(const std::string_view Text) {
    if (Text == "loading") return ConnectPlayState::Loading;
    if (Text == "playing") return ConnectPlayState::Playing;
    if (Text == "paused") return ConnectPlayState::Paused;
    return ConnectPlayState::Idle;
}

namespace ConnectProtocol {

Result<ConnectServerFrame> ParseServerFrame(const std::string_view Text) {
    if (Text.size() > MaxInboundFrameBytes) {
        return MakeError(ErrorCode::InvalidArgument, "frame too large");
    }
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 12, .MaxBytes = MaxInboundFrameBytes});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (Result<void> Env = JamProtocol::Validate("envelope", "ServerEnvelope", *Doc); !Env) {
        return std::unexpected(Env.error());
    }
    ConnectServerFrame Frame;
    Frame.Type = (*Doc)["type"].get<std::string>();
    if (!Contains(ServerEvents, Frame.Type)) {
        return MakeError(ErrorCode::NotFound, Frame.Type); // pattern-checked: safe to name in a log
    }
    if (Result<void> Body = JamProtocol::Validate("connect_events", Frame.Type, (*Doc)["payload"]); !Body) {
        return std::unexpected(Body.error());
    }
    Frame.Payload = std::move((*Doc)["payload"]);
    return Frame;
}

Result<std::string> BuildClientFrame(const std::string_view Type, const nlohmann::json& Payload, const std::uint64_t Seq, const std::int64_t WallMs) {
    if (Result<void> Body = JamProtocol::Validate("connect_commands", Type, Payload); !Body) {
        return std::unexpected(Body.error());
    }
    const nlohmann::json Frame = {{"type", Type}, {"seq", Seq}, {"ts", std::max<std::int64_t>(0, WallMs)}, {"payload", Payload}};
    std::string Text = Frame.dump();
    if (Text.size() > 64 * 1024) {
        return MakeError(ErrorCode::InvalidArgument, "frame too large");
    }
    return Text;
}

Result<nlohmann::json> ParseE2ePlaintext(const std::string_view Text) {
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 10, .MaxBytes = 64 * 1024});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (Result<void> Env = JamProtocol::Validate("connect_e2e", "Envelope", *Doc); !Env) {
        return std::unexpected(Env.error());
    }
    const std::string Kind = (*Doc)["kind"].get<std::string>();
    if (Kind == "rekey_ack") {
        return Doc; // empty body by definition
    }
    if (!Contains(E2eKinds, Kind)) {
        return MakeError(ErrorCode::NotFound, Kind);
    }
    if (Result<void> Body = JamProtocol::Validate("connect_e2e", Kind, (*Doc)["body"]); !Body) {
        return std::unexpected(Body.error());
    }
    return Doc;
}

Result<void> ValidateE2eBody(const std::string_view Kind, const nlohmann::json& Body) { return JamProtocol::Validate("connect_e2e", Kind, Body); }

nlohmann::json EncodeTrack(const JamTrack& Track) {
    JamTrack T = Track;
    T.Title = Cut(T.Title.empty() ? T.VideoId : T.Title, 200);
    T.Artist = Cut(T.Artist, 200);
    T.Album = Cut(T.Album, 200);
    T.DurationMs = std::clamp<std::int64_t>(T.DurationMs, 0, 86'400'000);
    if (!T.ThumbnailUrl.empty() && !IsAllowedImageUrl(T.ThumbnailUrl)) {
        T.ThumbnailUrl.clear(); // only allowlisted https image hosts travel
    }
    return JamProtocol::EncodeTrack(T);
}

JamTrack DecodeTrack(const nlohmann::json& Json) { return DecodeTrackSafe(Json); }

nlohmann::json EncodePresence(const ConnectPresence& P) {
    nlohmann::json Out = {{"name", Cut(P.Name.empty() ? std::string("Unrecorded") : P.Name, 64)},
                          {"type", ToWire(P.Type)},
                          {"can_play", P.bCanPlay},
                          {"active", P.bActive},
                          {"epoch", P.Epoch},
                          {"state", ToWire(P.State)},
                          {"pos_ms", std::clamp<std::int64_t>(P.PosMs, 0, 86'400'000)},
                          {"at_server_ms", std::max<std::int64_t>(0, P.AtServerMs)},
                          {"duration_ms", std::clamp<std::int64_t>(P.DurationMs, 0, 86'400'000)},
                          {"volume", std::clamp(P.Volume, 0, 100)},
                          {"muted", P.bMuted},
                          {"shuffle", P.bShuffle},
                          {"repeat", ToWire(P.Repeat)},
                          {"queue_len", std::clamp(P.QueueLen, 0, 100000)}};
    if (P.Now && !P.Now->VideoId.empty()) {
        Out["now"] = EncodeTrack(*P.Now);
    }
    return Out;
}

ConnectPresence DecodePresence(const nlohmann::json& B) {
    ConnectPresence P;
    P.Name = B["name"].get<std::string>();
    P.Type = DeviceTypeFromWire(B["type"].get<std::string>());
    P.bCanPlay = B["can_play"].get<bool>();
    P.bActive = B["active"].get<bool>();
    P.Epoch = B["epoch"].get<std::uint64_t>();
    P.State = PlayStateFromWire(B["state"].get<std::string>());
    if (B.contains("now")) {
        P.Now = DecodeTrackSafe(B["now"]);
    }
    P.PosMs = B["pos_ms"].get<std::int64_t>();
    P.AtServerMs = B["at_server_ms"].get<std::int64_t>();
    P.DurationMs = B["duration_ms"].get<std::int64_t>();
    P.Volume = B["volume"].get<int>();
    P.bMuted = B["muted"].get<bool>();
    P.bShuffle = B["shuffle"].get<bool>();
    P.Repeat = RepeatFromWire(B["repeat"].get<std::string>());
    P.QueueLen = B["queue_len"].get<int>();
    return P;
}

nlohmann::json EncodeContext(const ConnectQueueContext& C) {
    nlohmann::json Out = {{"kind", C.Kind.empty() ? std::string("none") : C.Kind}};
    if (!C.Id.empty()) {
        Out["id"] = Cut(C.Id, 128);
    }
    if (!C.Title.empty()) {
        Out["title"] = Cut(C.Title, 200);
    }
    if (!C.Radio.empty()) {
        Out["radio"] = Cut(C.Radio, 128);
    }
    if (!JamProtocol::Validate("connect_e2e", "QueueContext", Out)) {
        return nlohmann::json{{"kind", "none"}};
    }
    return Out;
}

ConnectQueueContext DecodeContext(const nlohmann::json& J) {
    ConnectQueueContext C;
    C.Kind = J.value("kind", std::string("none"));
    C.Id = J.value("id", std::string());
    C.Title = J.value("title", std::string());
    C.Radio = J.value("radio", std::string());
    return C;
}

nlohmann::json EncodeCommand(const std::string& CmdId, const ConnectCommand& C) {
    nlohmann::json Out = {{"cmd_id", CmdId}, {"action", C.Action}};
    const std::string& A = C.Action;
    if (A == "seek") {
        Out["pos_ms"] = std::clamp<std::int64_t>(C.PosMs, 0, 86'400'000);
    } else if (A == "volume") {
        Out["volume"] = std::clamp(C.Volume, 0, 100);
    } else if (A == "mute" || A == "shuffle") {
        Out["flag"] = C.bFlag;
    } else if (A == "repeat") {
        Out["repeat"] = ToWire(C.Repeat);
    } else if (A == "queue_add" || A == "queue_next" || A == "play_here") {
        nlohmann::json Tracks = nlohmann::json::array();
        for (const JamTrack& T : C.Tracks) {
            if (Tracks.size() >= 100) {
                break;
            }
            Tracks.push_back(EncodeTrack(T));
        }
        Out["tracks"] = std::move(Tracks);
        if (A == "play_here") {
            Out["index"] = std::clamp(C.Index, 0, static_cast<int>(std::max<std::size_t>(1, C.Tracks.size()) - 1));
            if (C.Context) {
                Out["context"] = EncodeContext(*C.Context);
            }
        }
    } else if (A == "queue_remove" || A == "queue_jump") {
        Out["item"] = C.Item;
    } else if (A == "queue_move") {
        Out["item"] = C.Item;
        Out["to_index"] = std::clamp(C.ToIndex, 0, 100000);
    }
    return Out;
}

ConnectCommand DecodeCommand(const nlohmann::json& B) {
    ConnectCommand C;
    C.Action = B["action"].get<std::string>();
    C.PosMs = B.value("pos_ms", std::int64_t{0});
    C.Volume = B.value("volume", 0);
    C.bFlag = B.value("flag", false);
    C.Repeat = RepeatFromWire(B.value("repeat", std::string("off")));
    if (const auto It = B.find("tracks"); It != B.end()) {
        for (const nlohmann::json& T : *It) {
            C.Tracks.push_back(DecodeTrackSafe(T));
        }
    }
    C.Index = B.value("index", 0);
    C.Item = B.value("item", std::string());
    C.ToIndex = B.value("to_index", 0);
    if (const auto It = B.find("context"); It != B.end()) {
        C.Context = DecodeContext(*It);
    }
    return C;
}

} // namespace ConnectProtocol
} // namespace unsignedhx
