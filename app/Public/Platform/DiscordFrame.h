#pragma once
#include <cstdint>
#include <optional>

#include <QByteArray>
#include <QString>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief What Rich Presence shows: only the title, the artist and the play timestamps
     *        (plan 9.6). Nothing else about the user or the account leaves the app.
     */
    struct DiscordActivity {
        /** Track title (Discord "details"). */
        QString Title;
        /** Artists (Discord "state"). */
        QString Artist;
        /** Unix time in ms the track started (now − position); 0 = no timestamps (paused). */
        std::int64_t StartMs = 0;
        /** Unix time in ms the track ends; 0 = unknown. */
        std::int64_t EndMs = 0;

        /** @brief Same content (used to skip redundant updates). */
        bool operator==(const DiscordActivity& Other) const = default;
    };

    /**
     * @brief Discord's local RPC framing, written from the protocol description, no SDK (ADR-0050).
     *
     * A frame on `\\.\pipe\discord-ipc-N` is `opcode (u32 LE) | length (u32 LE) | JSON (UTF-8)`.
     * Opcodes: 0 handshake (`{"v":1,"client_id":"..."}`), 1 frame (commands such as
     * `SET_ACTIVITY` and their replies), 2 close, 3 ping, 4 pong.
     *
     * Everything here is pure, so it's unit-tested; the pipe I/O lives in DiscordPresence.
     */
    class DiscordFrame {
    public:
        /** Frame opcodes. */
        enum class Opcode : std::uint32_t { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };

        /** Size of the frame header. */
        static constexpr int HeaderSize = 8;
        /** Largest payload we accept from the pipe (Discord's replies are a few KB). */
        static constexpr std::uint32_t MaxPayload = 64 * 1024;
        /** Discord's limit for activity strings. */
        static constexpr int MaxTextLength = 128;

        /** @brief One frame: header plus payload. */
        static QByteArray Encode(Opcode Code, const QByteArray& Json);

        /**
         * @brief Reads a header.
         * @param Header At least HeaderSize bytes.
         * @param OutCode The opcode.
         * @param OutLength The payload length.
         * @return InvalidArgument for a short header, an unknown opcode or a payload over MaxPayload.
         */
        static Result<void> DecodeHeader(const QByteArray& Header, Opcode& OutCode, std::uint32_t& OutLength);

        /** @brief True for a Discord application id (a snowflake: 17 to 20 digits). */
        static bool IsValidClientId(const QString& ClientId);

        /** @brief The handshake payload. */
        static QByteArray HandshakeJson(const QString& ClientId);

        /**
         * @brief The SET_ACTIVITY payload. An empty optional clears the presence.
         * @param ProcessId Our process id (Discord ties the presence to it).
         * @param Activity What to show, or nothing.
         * @param Nonce Request id echoed in the reply.
         */
        static QByteArray SetActivityJson(std::uint32_t ProcessId, const std::optional<DiscordActivity>& Activity, const QString& Nonce);

        /** @brief Activity text as Discord accepts it: trimmed, at most 128 characters, or empty if under 2. */
        static QString FitText(const QString& Text);
    };
} // namespace unsignedhx
