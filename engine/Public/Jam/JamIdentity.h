#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/Ed25519.h"

namespace unsignedhx {
    /** @brief base64url without padding (RFC 4648 §5), as the Jam protocol uses for keys, nonces and signatures. */
    std::string Base64UrlEncode(std::span<const std::uint8_t> Bytes);
    /** @brief Decodes base64url without padding; InvalidArgument on any other character or a bad length. */
    Result<std::vector<std::uint8_t>> Base64UrlDecode(std::string_view Text);

    /**
     * @brief This install's Jam key (ADR-0063, ADR-0071): an Ed25519 seed kept DPAPI-protected on disk.
     *
     * File: `<Data>/jam-key.bin`, a DPAPI blob (user-bound, app-specific entropy, like
     * `cookies.bin`) of a version byte plus the 32-byte seed. Created on first use, written
     * atomically. The seed never leaves this object: callers get the public key and signatures.
     *
     * What it protects against: other Windows users, offline disk theft, backups. Not: malware
     * running as this user (the same accepted risk as the YouTube cookies, SECURITY.md).
     *
     * @note Immutable after construction; safe to share across threads.
     * @see Ed25519, JamClient
     */
    class JamIdentity {
    public:
        /**
         * @brief Loads the key, or creates and stores a new one if the file doesn't exist.
         * @param File Usually Paths::GetDataDir() / "jam-key.bin".
         * @return CryptoError if the file exists but can't be decrypted (another user, tampered):
         *         it is NOT silently replaced, so a broken key never rotates identity unnoticed.
         */
        static Result<JamIdentity> LoadOrCreate(const std::filesystem::path& File);
        /** @brief An in-memory identity from a fixed seed (tests, headless CLI participants). */
        static JamIdentity FromSeed(const Ed25519::Seed& Seed);
        /** @brief A fresh random in-memory identity (headless participants that must not touch disk). */
        static Result<JamIdentity> CreateEphemeral();

        JamIdentity(const JamIdentity& Other) = default;
        JamIdentity& operator=(const JamIdentity& Other) = default;
        ~JamIdentity();

        /** @brief Raw public key, base64url without padding (43 characters). */
        const std::string& GetPublicKey() const { return PublicKeyB64; }

        /**
         * @brief The exact bytes the hello signs (UTF-8, `\n` = 0x0A):
         *        `unrecorded-jam-v1\nhello\n{session_id}\n{nonce}\n{public_key}`.
         */
        static std::string HelloSigningInput(std::string_view SessionId, std::string_view Nonce, std::string_view PublicKey);

        /**
         * @brief Signs the hello for one challenge.
         * @param SessionId Room id.
         * @param Nonce The challenge nonce as received (base64url).
         * @return The signature, base64url without padding (86 characters).
         */
        std::string SignHello(std::string_view SessionId, std::string_view Nonce) const;

        /**
         * @brief The bytes an Unrecorded Connect hello signs (ADR-0200; distinct prefix, so neither
         *        hello can stand in for the other): `unrecorded-connect-v1\nhello\n{nonce}\n{public_key}`.
         */
        static std::string ConnectHelloSigningInput(std::string_view Nonce, std::string_view PublicKey);

        /**
         * @brief Signs a Connect hello for one challenge with this install's key (a device's key in
         *        its Connect group is the same per-install key as the Jam's, ADR-0036).
         * @param Nonce The challenge nonce as received.
         * @return base64url signature (86 characters).
         */
        std::string SignConnectHello(std::string_view Nonce) const;

    private:
        JamIdentity() = default;

        /** The secret seed (wiped in the destructor). */
        Ed25519::Seed Secret{};
        /** Encoded public key. */
        std::string PublicKeyB64;
    };
} // namespace unsignedhx
