#include "engine/Public/Jam/JamRoom.h"

#include <algorithm>

#include "engine/Public/Jam/JamProtocol.h"

namespace unsignedhx::JamRoom {

Result<void> ApplyDelta(JamRoomState& Room, const nlohmann::json& Payload) {
    const std::string Op = Payload.value("op", "");
    if (Op == "queue_add") {
        JamQueueItem Item = JamProtocol::DecodeQueueItem(Payload["item"]);
        const auto Index = Payload.value("index", std::size_t{0});
        if (Index > Room.Queue.size()) {
            return MakeError(ErrorCode::InvalidState, "queue_add past the end");
        }
        Room.Queue.insert(Room.Queue.begin() + static_cast<std::ptrdiff_t>(Index), std::move(Item));
        return {};
    }
    if (Op == "queue_remove") {
        const std::string Id = Payload.value("item_id", "");
        const auto It = std::find_if(Room.Queue.begin(), Room.Queue.end(), [&](const JamQueueItem& Q) { return Q.ItemId == Id; });
        if (It == Room.Queue.end()) {
            return MakeError(ErrorCode::InvalidState, "queue_remove of an unknown item");
        }
        Room.Queue.erase(It);
        return {};
    }
    if (Op == "queue_move") {
        const std::string Id = Payload.value("item_id", "");
        const auto It = std::find_if(Room.Queue.begin(), Room.Queue.end(), [&](const JamQueueItem& Q) { return Q.ItemId == Id; });
        if (It == Room.Queue.end()) {
            return MakeError(ErrorCode::InvalidState, "queue_move of an unknown item");
        }
        JamQueueItem Item = std::move(*It);
        Room.Queue.erase(It);
        const std::size_t To = std::min(Payload.value("to_index", std::size_t{0}), Room.Queue.size());
        Room.Queue.insert(Room.Queue.begin() + static_cast<std::ptrdiff_t>(To), std::move(Item));
        return {};
    }
    if (Op == "now_playing") {
        if (const auto& Np = Payload["now_playing"]; Np.is_object()) {
            Room.NowPlaying = JamProtocol::DecodeQueueItem(Np);
        } else {
            Room.NowPlaying.reset();
        }
        Room.Playback = JamProtocol::DecodePlayback(Payload["playback"]);
        return {};
    }
    if (Op == "playback") {
        Room.Playback = JamProtocol::DecodePlayback(Payload["playback"]);
        return {};
    }
    return MakeError(ErrorCode::InvalidState, "unknown delta");
}

void ApplyJoined(JamRoomState& Room, const nlohmann::json& Payload) {
    JamParticipant P = JamProtocol::DecodeParticipant(Payload["participant"]);
    std::erase_if(Room.Participants, [&](const JamParticipant& E) { return E.ParticipantId == P.ParticipantId; });
    Room.Participants.push_back(std::move(P));
}

void ApplyLeft(JamRoomState& Room, const nlohmann::json& Payload) {
    const std::string Id = Payload.value("participant_id", "");
    std::erase_if(Room.Participants, [&](const JamParticipant& E) { return E.ParticipantId == Id; });
}

void ApplyHostChanged(JamRoomState& Room, const nlohmann::json& Payload) {
    const auto& Host = Payload["host_id"];
    Room.HostId = Host.is_string() ? Host.get<std::string>() : std::string{};
}

JamChatMessage ApplyChat(JamRoomState& Room, const nlohmann::json& Payload) {
    JamChatMessage Message = JamProtocol::DecodeChat(Payload["message"]);
    Room.RecentChat.push_back(Message);
    if (Room.RecentChat.size() > MaxChat) {
        Room.RecentChat.erase(Room.RecentChat.begin(), Room.RecentChat.begin() + static_cast<std::ptrdiff_t>(Room.RecentChat.size() - MaxChat));
    }
    return Message;
}

const JamParticipant* FindParticipant(const JamRoomState& Room, const std::string& ParticipantId) {
    for (const JamParticipant& P : Room.Participants) {
        if (P.ParticipantId == ParticipantId) {
            return &P;
        }
    }
    return nullptr;
}

} // namespace unsignedhx::JamRoom
