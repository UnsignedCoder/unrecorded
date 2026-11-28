#pragma once
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief What the client expects of one Jam server's identity (ADR-0190).
     *
     * A server with pinned keys must prove it holds one of them (a signature over our fresh nonce)
     * before anything personal is sent to it: the REST pre-flight before CreateRoom or ResolveJoin,
     * and `server_auth` on every socket before hello. Without pinned keys the server is
     * "unverified": TLS only, as before.
     */
    struct JamServerTrust {
        /** The server id the proof must name ("eu-1"); empty accepts any id (custom servers). */
        std::string ServerId;
        /** Accepted signing keys: raw Ed25519, base64url (current and next, ADR-0190). Empty = unpinned. */
        std::vector<std::string> PinnedKeys;
        /** The proof must list the TLS certificate we were served (built-in servers). */
        bool bRequireChannelBinding = false;

        /** @brief True if the server must prove its identity. */
        bool IsPinned() const { return !PinnedKeys.empty(); }
    };

    /** @brief A proof that checked out. */
    struct JamServerAuthResult {
        /** The server id it named. */
        std::string ServerId;
        /** The pinned key that signed it. */
        std::string PublicKey;
        /** Certificate hashes it vouched for (lower-case hex SHA-256 of the DER), possibly empty. */
        std::vector<std::string> TlsCertSha256;
        /** The proof was bound to the TLS certificate we observed. */
        bool bChannelBound = false;
    };

    /**
     * @brief Client side of server authentication (ADR-0190, JAM_PROTOCOL.md "Server authentication").
     *
     * Signed input (UTF-8, `\n` = 0x0A):
     * `unrecorded-jam-server-auth-v1\n{context}\n{server_id}\n{session_id}\n{nonce}\n{cert,cert,...}`,
     * with context "rest" (session "") for `POST /v1/server-auth` and "ws" (the room's session id)
     * on the socket. Distinct from the hello prefix (`unrecorded-jam-v1\nhello\n`) so neither
     * signature can stand in for the other.
     *
     * @note Pure functions; thread-safe.
     */
    namespace JamServerAuth {
        /** The domain-separation prefix. */
        inline constexpr std::string_view Prefix = "unrecorded-jam-server-auth-v1";
        /** Context of the REST pre-flight. */
        inline constexpr std::string_view ContextRest = "rest";
        /** Context of a room's socket. */
        inline constexpr std::string_view ContextWs = "ws";
        /** What the user sees when a pinned server fails verification. */
        inline constexpr std::string_view FailureText = "Couldn't verify the Jam server. It may have moved or been replaced, so nothing was sent.";

        /** @brief The exact bytes a proof signs. */
        std::string SigningInput(std::string_view Context, std::string_view ServerId, std::string_view SessionId, std::string_view Nonce,
                                 std::span<const std::string> CertHashes);

        /** @brief 32 fresh random bytes, base64url (43 characters); CryptoError if the RNG fails. */
        Result<std::string> NewNonce();

        /**
         * @brief Checks a proof (a schema-validated ServerProof object) against what we pinned.
         * @param Trust What this server must prove.
         * @param Context ContextRest or ContextWs.
         * @param SessionId "" for REST, the room id on the socket.
         * @param Nonce The nonce we sent.
         * @param ObservedCertSha256 Hex SHA-256 of the TLS leaf we were served; "" if the connection isn't TLS.
         * @param bTls The connection is TLS (https/wss).
         * @param Proof The payload.
         * @return The result, or CryptoError whose Message names the failed check (safe to log: no secrets).
         */
        Result<JamServerAuthResult> Verify(const JamServerTrust& Trust, std::string_view Context, std::string_view SessionId, std::string_view Nonce,
                                           std::string_view ObservedCertSha256, bool bTls, const nlohmann::json& Proof);

        /**
         * @brief After a verified pre-flight, checks a later response on another connection came
         *        from a certificate the proof vouched for (no-op when it vouched for none).
         */
        bool CertificateMatches(const JamServerAuthResult& Verified, std::string_view ObservedCertSha256, bool bTls);

        /** @brief Short public fingerprint: the first 16 hex digits of SHA-256(raw key), in groups of 4 ("a1b2 c3d4 e5f6 0718"). */
        std::string Fingerprint(std::string_view PublicKeyB64);

        /**
         * @brief Parses the `jam.server_key` setting: one or two base64url Ed25519 public keys
         *        separated by commas or whitespace.
         * @return The keys (empty for an empty setting), or InvalidArgument with a user-facing reason.
         */
        Result<std::vector<std::string>> ParsePinnedKeys(std::string_view Text);
    } // namespace JamServerAuth
} // namespace unsignedhx
