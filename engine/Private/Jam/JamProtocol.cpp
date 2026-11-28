#include "engine/Public/Jam/JamProtocol.h"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <memory>
#include <mutex>

#include <valijson/adapters/nlohmann_json_adapter.hpp>
#include <valijson/schema.hpp>
#include <valijson/schema_parser.hpp>
#include <valijson/validation_results.hpp>
#include <valijson/validator.hpp>

#include "engine/Public/Core/Json.h"
#include "generated/JamSchemas.h"

namespace unsignedhx::JamProtocol {

namespace {
    /** One known server event and how it counts for seq. */
    struct EventKind {
        std::string_view Name;
        JamSeqKind Kind;
    };

    /** The fixed event table (SERVER_EVENT_TYPES in jam-types.ts). */
    constexpr std::array<EventKind, 17> Events = {{
        {"challenge", JamSeqKind::Private},
        {"server_proof", JamSeqKind::Private},
        {"welcome", JamSeqKind::Private},
        {"host_granted", JamSeqKind::Private},
        {"state_snapshot", JamSeqKind::Private},
        {"state_delta", JamSeqKind::State},
        {"playhead", JamSeqKind::Volatile},
        {"reaction_burst", JamSeqKind::Volatile},
        {"chat_message", JamSeqKind::State},
        {"host_changed", JamSeqKind::State},
        {"participant_joined", JamSeqKind::State},
        {"participant_left", JamSeqKind::State},
        {"ack", JamSeqKind::Private},
        {"pong", JamSeqKind::Private},
        {"error", JamSeqKind::Private},
        {"room_closed", JamSeqKind::State},
        {"join_token_rotated", JamSeqKind::Private},
    }};

    /** Client commands (CLIENT_COMMAND_TYPES). */
    constexpr std::array<std::string_view, 15> Commands = {"hello",    "server_auth", "ping", "resync",        "queue_add", "queue_remove",      "queue_move", "playback",
                                                           "playhead", "reaction",    "chat", "transfer_host", "kick",      "rotate_join_token", "leave"};

    /**
     * The embedded schema documents, parsed once, plus compiled per-definition validators.
     * Guarded by Mutex for creation; a compiled Schema is immutable afterwards.
     */
    struct Registry {
        std::once_flag Loaded;
        std::map<std::string, nlohmann::json, std::less<>> Documents;
        std::mutex Mutex;
        std::map<std::string, std::unique_ptr<valijson::Schema>, std::less<>> Compiled;
        bool bOk = false;

        void Load() {
            std::call_once(Loaded, [this] {
                const std::array<std::pair<const char*, std::string>, 8> Files = {{
                    {"common.schema.json", JamSchemaCommon()},
                    {"envelope.schema.json", JamSchemaEnvelope()},
                    {"events.schema.json", JamSchemaEvents()},
                    {"commands.schema.json", JamSchemaCommands()},
                    {"rest.schema.json", JamSchemaRest()},
                    // Unrecorded Connect (ADR-0200): its own socket, validated by ConnectProtocol.
                    {"connect_events.schema.json", JamSchemaConnect_events()},
                    {"connect_commands.schema.json", JamSchemaConnect_commands()},
                    {"connect_e2e.schema.json", JamSchemaConnect_e2e()},
                }};
                bOk = true;
                for (const auto& [Name, Text] : Files) {
                    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 64, .MaxBytes = 1024 * 1024});
                    if (!Doc) {
                        bOk = false;
                        continue;
                    }
                    Documents.emplace(Name, std::move(*Doc));
                }
            });
        }

        /** The compiled validator for File#/definitions/Definition, or null if it doesn't exist. */
        const valijson::Schema* Get(const std::string_view File, const std::string_view Definition) {
            Load();
            if (!bOk) {
                return nullptr;
            }
            const std::string Key = std::format("{}.schema.json#/definitions/{}", File, Definition);
            std::scoped_lock Lock(Mutex);
            if (const auto It = Compiled.find(Key); It != Compiled.end()) {
                return It->second.get();
            }
            const auto Doc = Documents.find(std::format("{}.schema.json", File));
            if (Doc == Documents.end() || !Doc->second.contains("definitions") || !Doc->second["definitions"].contains(std::string(Definition))) {
                return nullptr;
            }
            auto Schema = std::make_unique<valijson::Schema>();
            try {
                const nlohmann::json Root = {{"$ref", Key}};
                valijson::SchemaParser Parser(valijson::SchemaParser::kDraft7);
                const valijson::adapters::NlohmannJsonAdapter Adapter(Root);
                // Only the embedded documents resolve; anything else is a hard failure (no fetches).
                auto Fetch = [this](const std::string& Uri) -> const nlohmann::json* {
                    const auto Found = Documents.find(Uri);
                    return Found == Documents.end() ? nullptr : &Found->second;
                };
                auto Free = [](const nlohmann::json*) {};
                Parser.populateSchema(Adapter, *Schema, Fetch, Free);
            } catch (const std::exception&) {
                return nullptr;
            }
            const valijson::Schema* Out = Schema.get();
            Compiled.emplace(Key, std::move(Schema));
            return Out;
        }
    };

    Registry& Schemas() {
        static Registry Instance;
        return Instance;
    }

    Result<void> RunValidator(const valijson::Schema& Schema, const nlohmann::json& Document) {
        valijson::Validator Validator;
        valijson::ValidationResults Results;
        const valijson::adapters::NlohmannJsonAdapter Adapter(Document);
        try {
            if (Validator.validate(Schema, Adapter, &Results)) {
                return {};
            }
        } catch (const std::exception&) {
            return MakeError(ErrorCode::SchemaViolation, "validation aborted");
        }
        // Paths only, never values: hostile text must not reach the log.
        std::string Message;
        valijson::ValidationResults::Error Error;
        int Count = 0;
        while (Results.popError(Error) && Count < 4) {
            ++Count;
            std::string Path;
            for (const std::string& Segment : Error.context) {
                Path += Segment;
            }
            if (!Message.empty()) {
                Message += "; ";
            }
            Message += Path.substr(0, 120);
        }
        return MakeError(ErrorCode::SchemaViolation, "schema mismatch at " + Message);
    }

    std::string StringOr(const nlohmann::json& Json, const char* Key) {
        const auto It = Json.find(Key);
        return It != Json.end() && It->is_string() ? It->get<std::string>() : std::string{};
    }

    std::int64_t IntOr(const nlohmann::json& Json, const char* Key, const std::int64_t Default = 0) {
        const auto It = Json.find(Key);
        if (It == Json.end() || !It->is_number()) {
            return Default;
        }
        return It->is_number_float() ? static_cast<std::int64_t>(It->get<double>()) : It->get<std::int64_t>();
    }
} // namespace

bool IsKnownEvent(const std::string_view Type) {
    for (const EventKind& E : Events) {
        if (E.Name == Type) {
            return true;
        }
    }
    return false;
}

JamSeqKind SeqKindOf(const std::string_view Type) {
    for (const EventKind& E : Events) {
        if (E.Name == Type) {
            return E.Kind;
        }
    }
    return JamSeqKind::Private;
}

Result<void> Validate(const std::string_view File, const std::string_view Definition, const nlohmann::json& Document) {
    const valijson::Schema* Schema = Schemas().Get(File, Definition);
    if (!Schema) {
        return MakeError(ErrorCode::InvalidArgument, std::format("no schema {}#{}", File, Definition));
    }
    return RunValidator(*Schema, Document);
}

Result<JamServerFrame> ParseServerFrame(const std::string_view Text) {
    if (Text.size() > MaxInboundFrameBytes) {
        return MakeError(ErrorCode::InvalidArgument, "frame too large");
    }
    // Real frames nest about 6 levels deep (snapshot > room > queue > item > track).
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxInboundFrameBytes});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (Result<void> Env = Validate("envelope", "ServerEnvelope", *Doc); !Env) {
        return std::unexpected(Env.error());
    }
    JamServerFrame Frame;
    Frame.Type = (*Doc)["type"].get<std::string>();
    if (!IsKnownEvent(Frame.Type)) {
        // The envelope pattern already limits it to [a-z_]{1,32}: safe to name in a log.
        return MakeError(ErrorCode::NotFound, Frame.Type);
    }
    if (Result<void> Body = Validate("events", Frame.Type, (*Doc)["payload"]); !Body) {
        return MakeError(ErrorCode::SchemaViolation, Frame.Type + ": " + Body.error().Message);
    }
    Frame.Seq = (*Doc)["seq"].get<std::uint64_t>();
    Frame.Ts = (*Doc)["ts"].get<std::int64_t>();
    Frame.Payload = std::move((*Doc)["payload"]);
    return Frame;
}

Result<std::string> BuildClientFrame(const std::string_view Type, const nlohmann::json& Payload, const std::uint64_t Seq, const std::int64_t WallMs) {
    bool bKnown = false;
    for (const std::string_view Name : Commands) {
        bKnown = bKnown || Name == Type;
    }
    if (!bKnown) {
        return MakeError(ErrorCode::InvalidArgument, "unknown command");
    }
    if (Result<void> Body = Validate("commands", Type, Payload); !Body) {
        return MakeError(ErrorCode::SchemaViolation, std::format("{}: {}", Type, Body.error().Message));
    }
    const nlohmann::json Envelope = {{"type", std::string(Type)}, {"seq", Seq}, {"ts", WallMs < 0 ? 0 : WallMs}, {"payload", Payload}};
    if (Result<void> Env = Validate("envelope", "ClientEnvelope", Envelope); !Env) {
        return std::unexpected(Env.error());
    }
    std::string Text = Envelope.dump();
    if (Text.size() > MaxOutboundFrameBytes) {
        return MakeError(ErrorCode::InvalidArgument, "command too large");
    }
    return Text;
}

Result<void> ValidateClientFrame(const nlohmann::json& Frame) {
    if (Result<void> Env = Validate("envelope", "ClientEnvelope", Frame); !Env) {
        return Env;
    }
    const std::string Type = Frame["type"].get<std::string>();
    if (std::find(Commands.begin(), Commands.end(), std::string_view(Type)) == Commands.end()) {
        return MakeError(ErrorCode::NotFound, Type);
    }
    return Validate("commands", Type, Frame["payload"]);
}

JamTrack DecodeTrack(const nlohmann::json& Json) {
    JamTrack Out;
    Out.VideoId = StringOr(Json, "video_id");
    Out.Title = StringOr(Json, "title");
    Out.Artist = StringOr(Json, "artist");
    Out.Album = StringOr(Json, "album");
    Out.DurationMs = IntOr(Json, "duration_ms");
    Out.ThumbnailUrl = StringOr(Json, "thumbnail_url");
    return Out;
}

JamQueueItem DecodeQueueItem(const nlohmann::json& Json) {
    JamQueueItem Out;
    Out.ItemId = StringOr(Json, "item_id");
    if (const auto It = Json.find("track"); It != Json.end() && It->is_object()) {
        Out.Track = DecodeTrack(*It);
    }
    Out.AddedBy = StringOr(Json, "added_by");
    Out.AddedAtMs = IntOr(Json, "added_at_ms");
    return Out;
}

JamParticipant DecodeParticipant(const nlohmann::json& Json) {
    JamParticipant Out;
    Out.ParticipantId = StringOr(Json, "participant_id");
    Out.DisplayName = StringOr(Json, "display_name");
    Out.AvatarUrl = StringOr(Json, "avatar_url");
    Out.ChannelId = StringOr(Json, "channel_id");
    Out.JoinedAtMs = IntOr(Json, "joined_at_ms");
    return Out;
}

JamPlayback DecodePlayback(const nlohmann::json& Json) {
    JamPlayback Out;
    const std::string Status = StringOr(Json, "status");
    Out.Status = Status == "playing" ? JamPlaybackStatus::Playing : Status == "paused" ? JamPlaybackStatus::Paused : JamPlaybackStatus::Stopped;
    Out.ItemId = StringOr(Json, "item_id");
    Out.PosMs = IntOr(Json, "pos_ms");
    Out.AtServerMs = IntOr(Json, "at_server_ms");
    return Out;
}

JamChatMessage DecodeChat(const nlohmann::json& Json) {
    JamChatMessage Out;
    Out.MessageId = StringOr(Json, "message_id");
    Out.ParticipantId = StringOr(Json, "participant_id");
    Out.DisplayName = StringOr(Json, "display_name");
    Out.Text = StringOr(Json, "text");
    Out.SentAtMs = IntOr(Json, "sent_at_ms");
    return Out;
}

JamRoomState DecodeRoom(const nlohmann::json& Json) {
    JamRoomState Out;
    Out.SessionId = StringOr(Json, "session_id");
    Out.Name = StringOr(Json, "name");
    Out.HostId = StringOr(Json, "host_id");
    if (const auto It = Json.find("participants"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& P : *It) {
            Out.Participants.push_back(DecodeParticipant(P));
        }
    }
    if (const auto It = Json.find("now_playing"); It != Json.end() && It->is_object()) {
        Out.NowPlaying = DecodeQueueItem(*It);
    }
    if (const auto It = Json.find("queue"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& Q : *It) {
            Out.Queue.push_back(DecodeQueueItem(Q));
        }
    }
    if (const auto It = Json.find("playback"); It != Json.end() && It->is_object()) {
        Out.Playback = DecodePlayback(*It);
    }
    if (const auto It = Json.find("recent_chat"); It != Json.end() && It->is_array()) {
        for (const nlohmann::json& C : *It) {
            Out.RecentChat.push_back(DecodeChat(C));
        }
    }
    Out.CreatedAtMs = IntOr(Json, "created_at_ms");
    return Out;
}

JamLimits DecodeLimits(const nlohmann::json& Json) {
    JamLimits Out;
    Out.QueueMax = static_cast<int>(IntOr(Json, "queue_max", Out.QueueMax));
    Out.ChatMaxChars = static_cast<int>(IntOr(Json, "chat_max_chars", Out.ChatMaxChars));
    Out.ParticipantsMax = static_cast<int>(IntOr(Json, "participants_max", Out.ParticipantsMax));
    Out.ReactionBurst = static_cast<int>(IntOr(Json, "reaction_burst", Out.ReactionBurst));
    Out.ChatBurst = static_cast<int>(IntOr(Json, "chat_burst", Out.ChatBurst));
    if (const auto It = Json.find("reaction_per_sec"); It != Json.end() && It->is_number()) {
        Out.ReactionPerSec = It->get<double>();
    }
    if (const auto It = Json.find("chat_per_sec"); It != Json.end() && It->is_number()) {
        Out.ChatPerSec = It->get<double>();
    }
    Out.FailoverGraceMs = IntOr(Json, "failover_grace_ms", Out.FailoverGraceMs);
    Out.TransitionLeadMs = IntOr(Json, "transition_lead_ms", Out.TransitionLeadMs);
    return Out;
}

nlohmann::json EncodeTrack(const JamTrack& Track) {
    nlohmann::json Out = {{"video_id", Track.VideoId}, {"title", Track.Title}, {"artist", Track.Artist}, {"duration_ms", Track.DurationMs}};
    if (!Track.Album.empty()) {
        Out["album"] = Track.Album;
    }
    if (!Track.ThumbnailUrl.empty()) {
        Out["thumbnail_url"] = Track.ThumbnailUrl;
    }
    return Out;
}

} // namespace unsignedhx::JamProtocol

namespace unsignedhx {
std::int64_t JamPlayback::PositionAt(const std::int64_t NowServerMs, const std::int64_t DurationMs) const {
    std::int64_t Pos = PosMs;
    if (Status == JamPlaybackStatus::Playing && NowServerMs > AtServerMs) {
        Pos += NowServerMs - AtServerMs;
    }
    if (DurationMs > 0 && Pos > DurationMs) {
        Pos = DurationMs;
    }
    return Pos < 0 ? 0 : Pos;
}
} // namespace unsignedhx
