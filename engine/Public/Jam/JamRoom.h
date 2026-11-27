#pragma once
#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Jam/JamTypes.h"

namespace unsignedhx {
    /**
     * @brief Applies validated server events to a JamRoomState (the client's copy of the room).
     *
     * Pure functions over already-validated payloads (JamProtocol::ParseServerFrame). An event
     * that doesn't fit the local copy (a remove of an unknown item, a move past the end) means
     * the copy diverged: the caller resyncs.
     *
     * @see docs/jam/JAM_PROTOCOL.md "Server → client events"
     */
    namespace JamRoom {
        /** Chat lines kept locally (the server's backfill size). */
        inline constexpr std::size_t MaxChat = 50;

        /**
         * @brief Applies a `state_delta` payload.
         * @return InvalidState if the local copy diverged (resync).
         */
        Result<void> ApplyDelta(JamRoomState& Room, const nlohmann::json& Payload);
        /** @brief participant_joined (replaces an entry with the same id). */
        void ApplyJoined(JamRoomState& Room, const nlohmann::json& Payload);
        /** @brief participant_left. */
        void ApplyLeft(JamRoomState& Room, const nlohmann::json& Payload);
        /** @brief host_changed. */
        void ApplyHostChanged(JamRoomState& Room, const nlohmann::json& Payload);
        /** @brief chat_message; returns the decoded message. */
        JamChatMessage ApplyChat(JamRoomState& Room, const nlohmann::json& Payload);
        /** @brief The participant with this id, or null. */
        const JamParticipant* FindParticipant(const JamRoomState& Room, const std::string& ParticipantId);
    } // namespace JamRoom
} // namespace unsignedhx
