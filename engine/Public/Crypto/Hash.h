#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace unsignedhx {
    /**
     * @brief Hashes through Windows CNG (BCrypt), so no third-party crypto library is needed.
     *
     * @note SHA-1 exists only because Google's SAPISIDHASH header format requires it. It is
     *       never used for anything security-bearing of our own. Use SHA-256 for that.
     * @see SapisidHash, AudioCacheManager (SHA256 file names)
     */
    namespace Hash {
        /** @brief SHA-1 digest (20 bytes). */
        std::array<std::uint8_t, 20> Sha1(std::span<const std::uint8_t> Data);
        /** @brief SHA-256 digest (32 bytes). */
        std::array<std::uint8_t, 32> Sha256(std::span<const std::uint8_t> Data);

        /** @brief Convenience overloads over string bytes. */
        std::array<std::uint8_t, 20> Sha1(std::string_view Text);
        std::array<std::uint8_t, 32> Sha256(std::string_view Text);

        /** @brief Lower-case hex encoding. */
        std::string ToHex(std::span<const std::uint8_t> Bytes);
    } // namespace Hash
} // namespace unsignedhx
