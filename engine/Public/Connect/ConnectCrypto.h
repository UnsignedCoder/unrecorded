#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/X25519.h"

namespace unsignedhx {
    /** @brief What a device derives from its group secret (ADR-0201). The secret itself stays in ConnectGroupStore. */
    struct ConnectGroupKeys {
        /** HKDF(G, "unrecorded-connect-v1 token"), base64url: sent in hello, never logged. */
        std::string Token;
        /** HKDF(G, "unrecorded-connect-v1 box"): the AES-256-GCM key of every group box. */
        std::array<std::uint8_t, 32> BoxKey{};
        /** base64url(SHA-256("unrecorded-connect-gid\n" + Token)[0..16]): what the server calls the group. */
        std::string GroupId;

        /** Wipes the key material. */
        void Wipe();
    };

    /** @brief The pairing key and the check code both screens show (connect-crypto.js pairSecrets). */
    struct ConnectPairSecrets {
        /** AES-256-GCM key of the two pairing boxes. */
        std::array<std::uint8_t, 32> Key{};
        /** The 6-digit check code ("042917"). */
        std::string Sas;
    };

    /**
     * @brief Unrecorded Connect crypto (ADR-0201, docs/jam/CONNECT.md "Keys and boxes"): the C++
     *        twin of `server/jam/web/connect/connect-crypto.js`, checked against it with shared
     *        test vectors and against the live server in the integration tests.
     *
     * - Group secret G: 32 random bytes; travels only inside a pairing box.
     * - Token / box key: HKDF-SHA256 of G (empty salt); group id = SHA-256 of the token, truncated.
     * - Group box: AES-256-GCM, random 12-byte nonce, AAD `unrecorded-connect-box-v1\n{gid}\n{from}\n{to or *}`,
     *   so a box can't be replayed to another device, as a broadcast, or as from someone else.
     * - Pairing: committed X25519 (the new device commits to its key before it sees the inviter's),
     *   pairing key and 6-digit check code from HKDF over the shared secret salted with the transcript hash.
     *
     * @note Pure functions; thread-safe.
     */
    namespace ConnectCrypto {
        /** AAD of the new device's sealed name and type. */
        inline constexpr std::string_view PairInfoAad = "unrecorded-connect-pair-info-v1";
        /** AAD of the sealed group secret. */
        inline constexpr std::string_view PairGrantAad = "unrecorded-connect-pair-grant-v1";
        /** Group secret length. */
        inline constexpr std::size_t SecretBytes = 32;

        /** @brief A new group secret from the system RNG. */
        Result<std::array<std::uint8_t, 32>> NewGroupSecret();
        /** @brief Token, box key and group id of a secret. */
        Result<ConnectGroupKeys> DeriveGroup(std::span<const std::uint8_t> Secret);
        /** @brief The server's device id for a key in a group (base64url, 22 characters). */
        std::string DeviceIdFor(std::string_view GroupId, std::string_view PublicKeyB64);
        /** @brief The AAD of a group box (To empty = to every device). */
        std::string BoxAad(std::string_view GroupId, std::string_view From, std::string_view To);

        /**
         * @brief Seals UTF-8 text: a SealedBox {"n", "c"} (base64url).
         * @return CryptoError if the RNG or CNG fails.
         */
        Result<nlohmann::json> Seal(std::span<const std::uint8_t> Key, std::string_view Aad, std::string_view Plaintext);
        /**
         * @brief Opens a SealedBox (already schema-checked).
         * @return CryptoError on any change to nonce, ciphertext, tag or AAD; InvalidArgument for bad base64url.
         */
        Result<std::string> Open(std::span<const std::uint8_t> Key, std::string_view Aad, const nlohmann::json& Box);

        /** @brief base64url(SHA-256("unrecorded-connect-commit-v1\n" + public key + nonce)). */
        std::string Commitment(const X25519::PublicKey& PublicKey, std::span<const std::uint8_t> Nonce);
        /**
         * @brief Pairing key and check code from the X25519 shared secret.
         * @param Shared The shared secret.
         * @param PairId The server's id for the attempt.
         * @param InviterPub The inviting device's ephemeral key.
         * @param JoinerPub The new device's ephemeral key.
         * @param JoinerNonce The 16 bytes it committed to.
         */
        Result<ConnectPairSecrets> PairSecrets(const X25519::PublicKey& Shared, std::string_view PairId, const X25519::PublicKey& InviterPub,
                                               const X25519::PublicKey& JoinerPub, std::span<const std::uint8_t> JoinerNonce);

        /**
         * @brief Reads a typed pairing code forgivingly (case, spaces, dashes; O -> 0, I/L -> 1).
         * @return The 8 canonical characters, or nullopt if it can't be a code.
         */
        std::optional<std::string> NormaliseCode(std::string_view Text);
        /** @brief "ABCD1234" -> "ABCD-1234" (display). */
        std::string FormatCode(std::string_view Code);

        /** @brief A new boot id (8 random bytes, base64url, 11 characters). */
        Result<std::string> NewBootId();
        /** @brief One plaintext envelope (connect_e2e Envelope). */
        std::string Envelope(std::string_view Boot, std::uint64_t N, std::int64_t ServerTimeMs, std::string_view Kind, const nlohmann::json& Body);
    } // namespace ConnectCrypto

    /**
     * @brief Drops replayed or stale group messages (connect_e2e Envelope): per sender, a counter that
     *        must grow within one boot id, a boot id it has left behind is never accepted again, and
     *        a timestamp within 60 s of our server clock.
     * @note Not thread-safe: owned by the Connect thread.
     */
    class ConnectReplayGuard {
    public:
        /** Largest accepted distance between a message's t and our server clock. */
        static constexpr std::int64_t MaxSkewMs = 60'000;
        /** Earlier boot ids remembered per sender. */
        static constexpr std::size_t MaxOldBoots = 8;

        /**
         * @brief True if the message is fresh (and records it).
         * @param From Sender device id (server-stamped).
         * @param Boot Its boot id.
         * @param N Its counter.
         * @param T Its server-time stamp.
         * @param ServerNowMs Our server-time estimate.
         */
        bool Accept(const std::string& From, const std::string& Boot, std::uint64_t N, std::int64_t T, std::int64_t ServerNowMs);
        /**
         * @brief Forgets senders we have heard nothing from for ForgetAfterMs, the only state that is
         *        safe to drop: anything they sent before then fails the clock check anyway.
         * @note Never forget a sender because the server says it went offline: the server is who we
         *       guard against, and a forged device_offline would reopen every box of the last
         *       minute to a replay (own-code exploit review 2026-11-28, ADR-0230).
         * @param ServerNowMs Our server-time estimate.
         */
        void Prune(std::int64_t ServerNowMs);
        /** @brief Forgets everything (new group: the old group's boxes no longer open). */
        void Clear() { Last.clear(); }
        /** @brief Senders remembered (tests). */
        std::size_t Size() const { return Last.size(); }

        /** Silence after which a sender's state may go: three times the clock window. */
        static constexpr std::int64_t ForgetAfterMs = 3 * MaxSkewMs;

    private:
        /** What we know about one sender. */
        struct Sender {
            /** Its current boot id. */
            std::string Boot;
            /** The last counter accepted in that boot. */
            std::uint64_t N = 0;
            /** Boots it has moved on from (oldest first). */
            std::vector<std::string> OldBoots;
            /** Our server time when we last accepted one of its messages. */
            std::int64_t LastAcceptedMs = 0;
        };
        /** Per sender device id. */
        std::map<std::string, Sender> Last;
    };
} // namespace unsignedhx
