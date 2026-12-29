#pragma once
#include <array>
#include <cstdint>
#include <span>

namespace unsignedhx {
    /**
     * @brief Ed25519 signatures (RFC 8032, "pure" Ed25519), our own implementation.
     *
     * Windows CNG has no Ed25519: `BCRYPT_ECC_CURVE_25519` is X25519 key agreement only, so the
     * Jam handshake key (ADR-0063) needs its own signer. This follows the well-known TweetNaCl
     * structure (16 × 16-bit limbs in int64, a constant-time Montgomery-ladder-style scalar
     * multiplication with conditional swaps, no secret-dependent branches or table lookups) and
     * uses CNG's SHA-512. It is checked against the RFC 8032 §7.1 test vectors and against
     * Node's `crypto.verify` in the Jam integration tests (ADR-0071).
     *
     * @note Signing is constant time with respect to the secret seed. Verify is not (it handles
     *       public data only) and rejects non-canonical S (S >= L) to avoid malleability.
     * @warning Wipe seeds after use (SecureMemory::Zero); this namespace never stores them.
     * @see JamIdentity, docs/jam/JAM_PROTOCOL.md "Identity and security"
     */
    namespace Ed25519 {
        /** Seed (the RFC 8032 "private key"): 32 random bytes. */
        using Seed = std::array<std::uint8_t, 32>;
        /** Encoded public key A (32 bytes). */
        using PublicKey = std::array<std::uint8_t, 32>;
        /** Signature R || S (64 bytes). */
        using Signature = std::array<std::uint8_t, 64>;

        /**
         * @brief Derives the public key from a seed (RFC 8032 §5.1.5).
         * @param Secret The 32-byte seed.
         */
        PublicKey DerivePublicKey(const Seed& Secret);

        /**
         * @brief Signs Message (RFC 8032 §5.1.6).
         * @param Secret The 32-byte seed.
         * @param Message Bytes to sign.
         * @return The 64-byte signature.
         */
        Signature Sign(const Seed& Secret, std::span<const std::uint8_t> Message);

        /**
         * @brief Verifies a signature (RFC 8032 §5.1.7, cofactorless check).
         * @param Key The signer's public key.
         * @param Message Signed bytes.
         * @param Sig The signature.
         * @return True if valid.
         */
        bool Verify(const PublicKey& Key, std::span<const std::uint8_t> Message, const Signature& Sig);
    } // namespace Ed25519
} // namespace unsignedhx
