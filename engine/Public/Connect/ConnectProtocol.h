#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Connect/ConnectTypes.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief One validated frame from the server on /v1/connect/ws. */
    struct ConnectServerFrame {
        /** Event type (a key of connect_events.schema.json). */
        std::string Type;
        /** The payload, valid for Type. */
        nlohmann::json Payload;
    };

    /** @brief One opened, validated, fresh message from another device of the group. */
    struct ConnectE2eMessage {
        /** Server-stamped sender. */
        std::string From;
        /** It was sent to every device. */
        bool bToAll = false;
        /** connect_e2e kind ("presence", "command", ...). */
        std::string Kind;
        /** Body, valid for Kind. */
        nlohmann::json Body;
    };

    /**
     * @brief The Connect wire format on the client (docs/jam/CONNECT.md), over the same embedded
     *        schemas as the server: `connect_events`, `connect_commands` and `connect_e2e`.
     *
     * Inbound server frames: size and depth capped, envelope checked, payload checked by type.
     * Device-to-device plaintexts (after the box opened) are checked as an Envelope, then the body by
     * kind, exactly like a server frame: another device is the user's own, but its messages still
     * pass through a server we don't trust with content.
     *
     * @note Pure functions; thread-safe.
     */
    namespace ConnectProtocol {
        /** The Connect protocol version (hello.connect). */
        inline constexpr int Version = 1;
        /** Largest inbound frame (the server caps at 64 KiB by default). */
        inline constexpr std::size_t MaxInboundFrameBytes = 256 * 1024;

        /** @brief Parses and validates one server frame. */
        Result<ConnectServerFrame> ParseServerFrame(std::string_view Text);
        /** @brief Builds and validates one client frame. */
        Result<std::string> BuildClientFrame(std::string_view Type, const nlohmann::json& Payload, std::uint64_t Seq, std::int64_t WallMs);
        /**
         * @brief Validates an opened plaintext: the envelope, then the body by kind.
         * @return The parsed envelope (v, boot, n, t, kind, body).
         */
        Result<nlohmann::json> ParseE2ePlaintext(std::string_view Text);
        /** @brief Checks a body before sealing it (a bug shows up here, not on the other device). */
        Result<void> ValidateE2eBody(std::string_view Kind, const nlohmann::json& Body);

        /** @brief presence <-> struct. */
        nlohmann::json EncodePresence(const ConnectPresence& Presence);
        ConnectPresence DecodePresence(const nlohmann::json& Body);
        /** @brief command <-> struct (CmdId separate). */
        nlohmann::json EncodeCommand(const std::string& CmdId, const ConnectCommand& Command);
        ConnectCommand DecodeCommand(const nlohmann::json& Body);
        /** @brief QueueContext <-> struct. */
        nlohmann::json EncodeContext(const ConnectQueueContext& Context);
        ConnectQueueContext DecodeContext(const nlohmann::json& Json);
        /** @brief A track for the wire: drops fields the schema would refuse (an empty album, a non-https thumbnail, over-long text). */
        nlohmann::json EncodeTrack(const JamTrack& Track);
        /** @brief A received track (validated): artwork only from *.ytimg.com, *.ggpht.com, *.googleusercontent.com. */
        JamTrack DecodeTrack(const nlohmann::json& Json);
    } // namespace ConnectProtocol
} // namespace unsignedhx
