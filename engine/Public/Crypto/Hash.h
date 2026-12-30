#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Hashes: Windows CNG (BCrypt) on the desktop, OpenSSL libcrypto on POSIX/Android
     *        (ADR-0248, ADR-0251). HKDF, hex and the string overloads are portable.
     *
     * @note SHA-1 exists only because Google's SAPISIDHASH header format requires it. It is
     *       never used for anything security-bearing of our own. Use SHA-256 for that.
     * @see SapisidHash, AudioCacheManager (HMAC-SHA256 file names)
     */
    namespace Hash {
        /** @brief SHA-1 digest (20 bytes). */
        std::array<std::uint8_t, 20> Sha1(std::span<const std::uint8_t> Data);
        /** @brief SHA-256 digest (32 bytes). */
        std::array<std::uint8_t, 32> Sha256(std::span<const std::uint8_t> Data);

        /** @brief SHA-512 digest (64 bytes): Ed25519 (RFC 8032) hashes with it. */
        std::array<std::uint8_t, 64> Sha512(std::span<const std::uint8_t> Data);

        /** @brief Convenience overloads over string bytes. */
        std::array<std::uint8_t, 20> Sha1(std::string_view Text);
        std::array<std::uint8_t, 32> Sha256(std::string_view Text);

        /**
         * @brief HMAC-SHA256 (RFC 2104), CNG or libcrypto.
         * @param Key MAC key (keys longer than the block size are hashed first, per the RFC).
         * @param Data Message.
         * @return The 32-byte MAC, or CryptoError if the platform call fails.
         */
        Result<std::array<std::uint8_t, 32>> HmacSha256(std::span<const std::uint8_t> Key, std::span<const std::uint8_t> Data);

        /**
         * @brief HKDF-SHA256 (RFC 5869): extract with Salt, expand with Info to Length bytes.
         *        Unrecorded Connect derives its group token, box key and pairing keys with it (ADR-0201).
         * @param Ikm Input key material.
         * @param Salt Salt (empty means 32 zero bytes, per the RFC).
         * @param Info Context string.
         * @param Length Output length, 1 to 255 * 32 bytes.
         * @return The bytes, or CryptoError / InvalidArgument.
         */
        Result<std::vector<std::uint8_t>> HkdfSha256(std::span<const std::uint8_t> Ikm, std::span<const std::uint8_t> Salt, std::string_view Info,
                                                     std::size_t Length);

        /** @brief Lower-case hex encoding. */
        std::string ToHex(std::span<const std::uint8_t> Bytes);
    } // namespace Hash
} // namespace unsignedhx
