#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief One REST answer from the Jam server. */
    struct JamHttpResponse {
        /** HTTP status. */
        int Status = 0;
        /** Body (capped at MaxBodyBytes). */
        std::string Body;
        /** Lower-case hex SHA-256 of the DER of the TLS leaf certificate served; "" for plain http (ADR-0190). */
        std::string TlsCertSha256;
    };

    /** @brief One WebSocket receive result. */
    struct JamWsMessage {
        /** The peer closed (or the connection died); CloseCode says why. */
        bool bClosed = false;
        /** Close status (1006 when the connection dropped without a close frame). */
        std::uint16_t CloseCode = 0;
        /** A complete UTF-8 text message. */
        std::string Text;
    };

    /**
     * @brief One Jam WebSocket connection (text frames only).
     *
     * Threads: one reader blocks in Receive; one writer calls SendText; Abort may be called from
     * any thread and unblocks the reader.
     */
    class IJamWebSocket {
    public:
        virtual ~IJamWebSocket() = default;
        /** @brief Sends one text message. */
        virtual Result<void> SendText(std::string_view Text) = 0;
        /**
         * @brief Blocks until a complete text message arrives or the socket closes. A message
         *        over MaxBytes or a binary frame closes the socket (1009 / 1003).
         */
        virtual Result<JamWsMessage> Receive(std::size_t MaxBytes) = 0;
        /** @brief Sends a close frame (best effort, doesn't wait for the answer). */
        virtual void Close(std::uint16_t Code) = 0;
        /** @brief Tears the connection down at once; a blocked Receive returns closed (1006). */
        virtual void Abort() = 0;
        /**
         * @brief Lower-case hex SHA-256 of the DER of the TLS leaf certificate this socket was
         *        upgraded over; "" for plain ws (ADR-0190 channel binding).
         */
        virtual std::string GetTlsCertSha256() const { return {}; }
    };

    /**
     * @brief Network access for the Jam client, behind an interface so the engine core stays
     *        platform-neutral (CONTRIBUTING rule 7) and tests can stand in.
     *
     * The Windows implementation is WinHTTP (ADR-0072): its built-in WebSocket client
     * (`WinHttpWebSocketCompleteUpgrade`) and plain requests, on its own session with cookies,
     * automatic logon and redirects off. It is entirely separate from the HttpClient that talks
     * to YouTube, so no YouTube cookie or token can reach a Jam server. No Origin header is sent.
     */
    class IJamTransport {
    public:
        /** Largest REST body read. */
        static constexpr std::size_t MaxBodyBytes = 256 * 1024;

        virtual ~IJamTransport() = default;
        /**
         * @brief A JSON REST call.
         * @param Method "GET" or "POST".
         * @param Url http(s) URL (http only for loopback, checked by JamLink first).
         * @param Body JSON body for POST (empty for GET).
         * @param Timeout Whole-request timeout.
         */
        virtual Result<JamHttpResponse> Request(std::string_view Method, const std::string& Url, const std::string& Body, std::chrono::milliseconds Timeout) = 0;
        /**
         * @brief Opens a WebSocket (ws:// or wss://).
         * @param Url The socket URL.
         * @param Timeout Connect and upgrade timeout.
         */
        virtual Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string& Url, std::chrono::milliseconds Timeout) = 0;
    };

    /** @brief The platform transport (WinHTTP on Windows, curl WebSockets elsewhere: CurlJamTransport.h). */
    std::unique_ptr<IJamTransport> CreateJamTransport();
} // namespace unsignedhx
