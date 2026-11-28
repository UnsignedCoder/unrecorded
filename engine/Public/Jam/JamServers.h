#pragma once
#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamTransport.h"

namespace unsignedhx {
    /**
     * @brief A Jam server that ships with the app (JAM_OPERATIONS.md, "Production: AWS"; ADR-0186).
     */
    struct JamBuiltinServer {
        /** Value stored in the `jam.server` setting ("eu-1"); also the id its proofs name. */
        std::string_view Id;
        /** Name shown in Settings. */
        std::string_view Label;
        /** https URL (TLS with a Let's Encrypt IP-address certificate). */
        std::string_view Url;
        /**
         * The server's pinned identity keys (ADR-0190): raw Ed25519, base64url. [0] is the key the
         * server signs with, [1] the pre-provisioned next key (kept on the host, never mounted into
         * the container), so a rotation doesn't break installed apps. Both were generated on the
         * server; only these public halves ever left it (JAM_OPERATIONS.md, "Server identity keys").
         */
        std::array<std::string_view, 2> Keys;
    };

    /** @brief One server a Create or Join may use, with what it must prove. */
    struct JamServerTarget {
        /** Server URL. */
        std::string Url;
        /** Name for the UI ("Europe (Ireland)"), or the URL for a custom server. */
        std::string Label;
        /** Pinned keys (or none: unverified, TLS only). */
        JamServerTrust Trust;
    };

    /**
     * @brief Where a Create or Join may go, in the order to try them.
     */
    struct JamServerPlan {
        /** The servers; empty when nothing is configured. */
        std::vector<JamServerTarget> Servers;
        /** Measure the round trip to each `/meta` once and try the fastest first ("Auto"). */
        bool bByLatency = false;

        /** @brief The servers' URLs, in order. */
        std::vector<std::string> Urls() const;
    };

    /** @brief The result of one round-trip probe. */
    struct JamServerProbe {
        /** Server URL as given. */
        std::string Url;
        /** Best round trip in ms, or nullopt when the server didn't answer as a Jam server. */
        std::optional<double> RttMs;
    };

    /**
     * @brief The `jam.server` choice: "auto", a built-in server id, or "custom" (`jam.server_url`).
     *
     * Share links carry only the join token (ADR-0048), not the server, so a join tries every
     * built-in server (the chosen or fastest one first) until one knows the token. Create goes to
     * one server: the chosen one, or the fastest with "auto".
     */
    namespace JamServers {
        /** The "lowest latency" choice (default). */
        inline constexpr std::string_view Auto = "auto";
        /** The user's own server (`jam.server_url`). */
        inline constexpr std::string_view Custom = "custom";

        /** @brief The built-in servers, in display order. */
        std::span<const JamBuiltinServer> Builtins();
        /** @brief The built-in server with this id, or nullptr. */
        const JamBuiltinServer* FindBuiltin(std::string_view Id);
        /**
         * @brief The choice in effect.
         * @param StoredChoice `jam.server` as stored ("" when absent).
         * @param CustomUrl `jam.server_url`.
         * @return StoredChoice when it is valid; otherwise "custom" if a custom URL is set (installs
         *         from before the built-in servers), else "auto".
         */
        std::string EffectiveChoice(std::string_view StoredChoice, std::string_view CustomUrl);
        /** @brief What a built-in server must prove: its id, its pinned keys, channel binding. */
        JamServerTrust TrustFor(const JamBuiltinServer& Server);
        /**
         * @brief Servers for a new room.
         * @param CustomKeys `jam.server_key` for a custom server (empty: unverified, TLS only).
         */
        JamServerPlan PlanCreate(std::string_view Choice, std::string_view CustomUrl, const std::vector<std::string>& CustomKeys = {});
        /** @brief Servers to look a join token up on. */
        JamServerPlan PlanJoin(std::string_view Choice, std::string_view CustomUrl, const std::vector<std::string>& CustomKeys = {});
        /**
         * @brief Orders probed servers: answering ones by round trip (ties keep their order), then
         *        the silent ones in their original order.
         */
        std::vector<std::string> OrderByLatency(const std::vector<JamServerProbe>& Probes);
        /**
         * @brief Times `GET /meta` on a server, twice, and keeps the faster (the first request
         *        also pays for the TCP and TLS handshakes).
         * @return The round trip in ms, or nullopt if the URL is invalid, the server is unreachable,
         *         or the answer isn't an Unrecorded Jam server's.
         */
        std::optional<double> MeasureRtt(IJamTransport& Net, const std::string& ServerUrl, std::chrono::milliseconds Timeout);
    } // namespace JamServers
} // namespace unsignedhx
