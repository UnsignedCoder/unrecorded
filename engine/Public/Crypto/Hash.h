#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Hashes through Windows CNG (BCrypt), so no third-party crypto library is needed.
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
         * @brief HMAC-SHA256 (RFC 2104) through CNG.
         * @param Key MAC key (CNG hashes keys longer than the block size, per the RFC).
         * @param Data Message.
         * @return The 32-byte MAC, or CryptoError if CNG fails.
         */
        Result<std::array<std::uint8_t, 32>> HmacSha256(std::span<const std::uint8_t> Key, std::span<const std::uint8_t> Data);

        /** @brief Lower-case hex encoding. */
        std::string ToHex(std::span<const std::uint8_t> Bytes);
    } // namespace Hash
} // namespace unsignedhx
