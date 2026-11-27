#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief A Jam server address, parsed and checked from the "Jam server URL" setting.
     *
     * Accepted: `https://` or `wss://` with any host (same server: REST over https, the socket
     * over wss), and plain `http://` / `ws://` **only** for `localhost`, `127.0.0.1` or `[::1]`
     * (tests and development, the server agent's rule 9). No userinfo, query or fragment; an
     * optional base path (`/jam`) is kept. Hosts are letters, digits, dots and dashes, or a
     * bracketed IPv6 literal.
     */
    struct JamServerAddress {
        /** TLS (https/wss). */
        bool bSecure = true;
        /** Host name or bracketed IPv6 literal. */
        std::string Host;
        /** TCP port (443/80 by default). */
        std::uint16_t Port = 443;
        /** Base path without a trailing slash ("" or "/jam"). */
        std::string BasePath;

        /** @brief "https://host:port/base" + Path. */
        std::string HttpUrl(std::string_view Path) const;
        /** @brief "wss://host:port/base" + Path. */
        std::string WebSocketUrl(std::string_view Path) const;
        /** @brief True for localhost / loopback literals. */
        bool IsLoopback() const;
    };

    /**
     * @brief Jam link helpers: the server URL setting and `unrecorded://jam/<join_token>` links (ADR-0048).
     */
    namespace JamLink {
        /**
         * @brief Parses a server URL.
         * @return InvalidArgument with a user-facing reason.
         */
        Result<JamServerAddress> ParseServerUrl(std::string_view Url);
        /** @brief True for a 128-bit join token in base64url (22 characters). */
        bool IsJoinToken(std::string_view Token);
        /** @brief `unrecorded://jam/<token>`. */
        std::string BuildShareLink(std::string_view JoinToken);
        /**
         * @brief Reads what the user pasted: a share link or a bare token (whitespace trimmed).
         * @return The join token, or InvalidArgument.
         */
        Result<std::string> ParseJoinInput(std::string_view Text);
        /** @brief True if a server-sent ws_path has the expected `/v1/rooms/<id>/ws` shape. */
        bool IsSafeWsPath(std::string_view Path);
    } // namespace JamLink
} // namespace unsignedhx
