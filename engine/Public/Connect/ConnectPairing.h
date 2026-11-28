#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Connect/ConnectCrypto.h"
#include "engine/Public/Connect/ConnectTypes.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/X25519.h"

namespace unsignedhx {
    /** @brief What the other side of a pairing says it is (sealed; a claim, shown as plain text). */
    struct ConnectPeerInfo {
        /** Device name. */
        std::string Name;
        /** Device kind. */
        ConnectDeviceType Type = ConnectDeviceType::Phone;
    };

    /**
     * @brief The inviting device's half of a pairing (CONNECT.md "Pairing"), a pure state machine.
     *
     * Code shown -> `pair_request` (the new device's commitment) -> we answer `pair_key` with a fresh
     * ephemeral X25519 key -> `pair_reveal` (its key and nonce: checked against the commitment, then
     * the pairing key and 6-digit check code are derived and its name opened) -> the user compares
     * the check codes on both screens and approves -> Grant() seals the group secret.
     *
     * Why the commitment: the new device fixes its key before it sees ours, so a relay in the middle
     * (the server, or anyone who got the code) gets one guess at making both check codes agree:
     * 1 in 10^6, and a failed guess burns the code.
     *
     * @note Not thread-safe: owned by the Connect thread. Steps out of order fail with InvalidState.
     */
    class ConnectInviterPairing {
    public:
        /** Where it is. */
        enum class Stage : std::uint8_t { CodeShown, KeySent, AwaitingApproval, Granted, Failed };

        /** @param InPairId The server's id. */
        explicit ConnectInviterPairing(std::string InPairId) : PairId(std::move(InPairId)) {}
        ~ConnectInviterPairing();
        ConnectInviterPairing(const ConnectInviterPairing&) = delete;
        ConnectInviterPairing& operator=(const ConnectInviterPairing&) = delete;

        /**
         * @brief A new device typed the code: records its commitment, makes our ephemeral key.
         * @return Our public key (base64url) for `pair_key`.
         */
        Result<std::string> OnRequest(std::string_view Commitment);
        /**
         * @brief The new device revealed its key: verifies the commitment, derives the pairing key
         *        and check code, and opens its name.
         * @return Its claimed name and type; CryptoError if the commitment or the box doesn't check out.
         */
        Result<ConnectPeerInfo> OnReveal(std::string_view JoinerPublicKey, std::string_view NonceB64, const nlohmann::json& InfoBox);
        /**
         * @brief The user approved: the group secret and our name, sealed for `pair_grant`.
         */
        Result<nlohmann::json> Grant(std::span<const std::uint8_t> GroupSecret, std::string_view OurName);

        /** @brief The server's id of the attempt. */
        const std::string& GetPairId() const { return PairId; }
        /** @brief Current stage. */
        Stage GetStage() const { return Current; }
        /** @brief The check code (after OnReveal). */
        const std::string& GetSas() const { return Secrets.Sas; }

    private:
        /** Server id. */
        std::string PairId;
        /** Stage. */
        Stage Current = Stage::CodeShown;
        /** The commitment received. */
        std::string CommitmentB64;
        /** Our ephemeral key. */
        X25519::PrivateKey Private{};
        /** Its public half. */
        X25519::PublicKey Public{};
        /** Derived after the reveal. */
        ConnectPairSecrets Secrets;
    };

    /**
     * @brief The new device's half of a pairing, a pure state machine.
     *
     * Begin() makes an ephemeral key and a 16-byte nonce and returns the commitment for `pair_hello`;
     * `pair_key` -> OnKey() derives the pairing key and check code and seals our name for
     * `pair_reveal`; `pair_granted` -> OnGranted() opens the group secret.
     *
     * @note Not thread-safe: owned by the Connect thread.
     */
    class ConnectJoinerPairing {
    public:
        /** Where it is. */
        enum class Stage : std::uint8_t { Committed, Revealed, Granted, Failed };

        /** @brief What OnKey produces for `pair_reveal`. */
        struct Reveal {
            /** Our public key, base64url. */
            std::string PublicKey;
            /** The nonce we committed to, base64url. */
            std::string Nonce;
            /** Our name and type, sealed with the pairing key. */
            nlohmann::json Info;
        };

        /** @brief What the grant held. */
        struct Grant {
            /** The group secret. */
            std::array<std::uint8_t, 32> Secret{};
            /** The inviting device's name (a claim). */
            std::string InviterName;
        };

        ConnectJoinerPairing() = default;
        ~ConnectJoinerPairing();
        ConnectJoinerPairing(const ConnectJoinerPairing&) = delete;
        ConnectJoinerPairing& operator=(const ConnectJoinerPairing&) = delete;

        /** @brief Makes the key and nonce. @return The commitment for `pair_hello`. */
        Result<std::string> Begin();
        /** @brief The inviting device's key arrived. */
        Result<Reveal> OnKey(std::string_view PairIdIn, std::string_view InviterPublicKey, const ConnectPeerInfo& Self);
        /** @brief The grant arrived. */
        Result<Grant> OnGranted(const nlohmann::json& GrantBox);

        /** @brief Current stage. */
        Stage GetStage() const { return Current; }
        /** @brief The check code (after OnKey). */
        const std::string& GetSas() const { return Secrets.Sas; }
        /** @brief The server's id of the attempt (after OnKey). */
        const std::string& GetPairId() const { return PairId; }

    private:
        /** Stage. */
        Stage Current = Stage::Committed;
        /** Server id. */
        std::string PairId;
        /** Our ephemeral key. */
        X25519::PrivateKey Private{};
        /** Its public half. */
        X25519::PublicKey Public{};
        /** The committed nonce. */
        std::array<std::uint8_t, 16> Nonce{};
        /** Derived after the key arrived. */
        ConnectPairSecrets Secrets;
    };

    /** @brief Parses a base64url X25519 key (43 characters, 32 bytes). */
    Result<X25519::PublicKey> ParseX25519Key(std::string_view Text);
} // namespace unsignedhx
