#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Jam/JamTypes.h"

namespace unsignedhx {
    /** @brief One validated server frame: the envelope plus its payload (already checked against its type). */
    struct JamServerFrame {
        /** Event name (a key of the fixed event table). */
        std::string Type;
        /** The room's broadcast counter. */
        std::uint64_t Seq = 0;
        /** Server time when sent. */
        std::int64_t Ts = 0;
        /** The payload, valid for Type. */
        nlohmann::json Payload;
    };

    /** @brief How a server event counts for seq (ADR-0066). */
    enum class JamSeqKind : std::uint8_t {
        /** Advances seq by one (state_delta, chat_message, host_changed, participant_*, room_closed). */
        State,
        /** Carries the current seq (playhead, reaction_burst). */
        Volatile,
        /** Carries the current seq (challenge, server_proof, welcome, state_snapshot, ack, pong, error, ...). */
        Private,
    };

    /**
     * @brief The Jam wire protocol on the client: schema validation and typed decoding.
     *
     * The five schema files in `protocol/jam/schemas/` are embedded at build time
     * (`generated/JamSchemas.h`) and compiled once into valijson schemas, one per message
     * type. `$ref`s resolve **only** against that embedded set: no file or network fetches.
     *
     * Inbound (JAM_PROTOCOL.md "C++ validation"): bounded parse (size and depth caps), envelope
     * check, a fixed table of event names (unknown types are dropped, logged by name only), then
     * the payload against `events.schema.json#/definitions/<type>`. Decoders below assume a
     * validated payload. Outbound commands are checked against `commands.schema.json` too, so a
     * client bug shows up here instead of as a server `bad_request`.
     *
     * @note Thread-safe after the first call (compiled schemas are immutable; built under call_once).
     * @see docs/jam/JAM_PROTOCOL.md, ADR-0065
     */
    namespace JamProtocol {
        /** Protocol version this client speaks. */
        inline constexpr int Version = 1;
        /** Largest inbound frame we accept (a full snapshot with 200 items and 50 chats fits well under). */
        inline constexpr std::size_t MaxInboundFrameBytes = 1024 * 1024;
        /** Largest outbound frame (the server closes at 16 KiB). */
        inline constexpr std::size_t MaxOutboundFrameBytes = 16 * 1024;

        /** @brief True if Type is a server event we know. */
        bool IsKnownEvent(std::string_view Type);
        /** @brief seq semantics of a known event. */
        JamSeqKind SeqKindOf(std::string_view Type);

        /**
         * @brief Parses and validates one inbound text frame.
         * @return The frame, or InvalidArgument (too big / too deep), ParseError, NotFound
         *         (unknown type; Message is the type name only) or SchemaViolation.
         */
        Result<JamServerFrame> ParseServerFrame(std::string_view Text);

        /**
         * @brief Validates a client command payload against `commands.schema.json` and wraps it
         *        in an envelope.
         * @param Type Command name.
         * @param Payload Its payload.
         * @param Seq The client's own counter.
         * @param WallMs Client wall clock (never trusted by the server).
         * @return The frame text, or SchemaViolation / InvalidArgument (unknown command, too big).
         */
        Result<std::string> BuildClientFrame(std::string_view Type, const nlohmann::json& Payload, std::uint64_t Seq, std::int64_t WallMs);

        /**
         * @brief Validates a whole client frame (envelope, known command, payload): the
         *        outbound check, also run on `client-*.json` examples in the tests.
         */
        Result<void> ValidateClientFrame(const nlohmann::json& Frame);

        /**
         * @brief Validates a document against a definition of one of the schema files.
         * @param File "events", "commands", "rest", "common", "envelope", or Unrecorded Connect's
         *        "connect_events", "connect_commands", "connect_e2e".
         * @param Definition Definition name ("CreateRoomResponse", "hello", ...).
         * @param Document The JSON.
         */
        Result<void> Validate(std::string_view File, std::string_view Definition, const nlohmann::json& Document);

        // --- Decoders (input already validated) ---
        /** @brief Track. */
        JamTrack DecodeTrack(const nlohmann::json& Json);
        /** @brief QueueItem. */
        JamQueueItem DecodeQueueItem(const nlohmann::json& Json);
        /** @brief Participant. */
        JamParticipant DecodeParticipant(const nlohmann::json& Json);
        /** @brief Playback. */
        JamPlayback DecodePlayback(const nlohmann::json& Json);
        /** @brief ChatMessage. */
        JamChatMessage DecodeChat(const nlohmann::json& Json);
        /** @brief RoomState. */
        JamRoomState DecodeRoom(const nlohmann::json& Json);
        /** @brief Limits. */
        JamLimits DecodeLimits(const nlohmann::json& Json);
        /** @brief Track to its wire form (for queue_add). */
        nlohmann::json EncodeTrack(const JamTrack& Track);
    } // namespace JamProtocol
} // namespace unsignedhx
