#pragma once
#include <array>
#include <cstdint>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief X25519 Diffie-Hellman (RFC 7748), our own implementation.
     *
     * CNG has `BCRYPT_ECC_CURVE_25519`, but its key blobs use a byte order and clamping of their
     * own that differ between Windows builds, and Unrecorded Connect pairing (ADR-0201) must agree
     * bit for bit with WebCrypto on a phone. So, like Ed25519, this follows TweetNaCl's
     * `crypto_scalarmult`: 16 x 16-bit limbs in int64, a Montgomery ladder with constant-time
     * conditional swaps, no secret-dependent branches or table lookups. Checked against the
     * RFC 7748 §5.2 and §6.1 vectors and against WebCrypto in the Connect integration tests.
     *
     * @note Pure functions; thread-safe. Callers wipe private keys (SecureMemory::Zero) after use.
     * @see ConnectCrypto, docs/jam/CONNECT.md "Pairing"
     */
    namespace X25519 {
        /** A private scalar (32 random bytes; clamped inside ScalarMult, per the RFC). */
        using PrivateKey = std::array<std::uint8_t, 32>;
        /** A public key or shared secret: a u-coordinate, little-endian. */
        using PublicKey = std::array<std::uint8_t, 32>;

        /**
         * @brief X25519(Scalar, U) (RFC 7748 §5): clamps the scalar, ignores the top bit of U.
         * @param Scalar 32 bytes.
         * @param U The peer's u-coordinate.
         */
        PublicKey ScalarMult(const PrivateKey& Scalar, const PublicKey& U);

        /** @brief The public key of Scalar: X25519(Scalar, 9). */
        PublicKey DerivePublicKey(const PrivateKey& Scalar);

        /**
         * @brief A fresh key pair from the system RNG.
         * @return CryptoError if the RNG fails (never a predictable key).
         */
        Result<PrivateKey> GeneratePrivateKey();

        /**
         * @brief The shared secret with a peer, refusing an all-zero result (a low-order peer key).
         *        RFC 7748 §6.1 makes this optional ("Both MAY check, without leaking extra
         *        information about the value of K, whether K is the all-zero value and abort if
         *        so"); we always check.
         * @return CryptoError for a low-order key.
         */
        Result<PublicKey> SharedSecret(const PrivateKey& Mine, const PublicKey& Theirs);
    } // namespace X25519
} // namespace unsignedhx
