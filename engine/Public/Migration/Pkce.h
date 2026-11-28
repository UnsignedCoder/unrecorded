#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief OAuth 2.0 Authorization Code with PKCE helpers (RFC 7636), for the Spotify sign-in
     *        (ADR-0192).
     *
     * Randomness comes from CNG (`BCryptGenRandom` with the system-preferred RNG), hashing from
     * CNG SHA-256 (Hash::Sha256). No third-party crypto.
     *
     * @note Thread-safe (stateless).
     */
    namespace Pkce {
        /** @brief Base64url without padding (RFC 4648 §5). */
        std::string Base64Url(std::span<const std::uint8_t> Bytes);

        /**
         * @brief Fills Out with cryptographically random bytes (BCryptGenRandom).
         * @return CryptoError if CNG fails (never silently weak randomness).
         */
        Result<void> RandomBytes(std::span<std::uint8_t> Out);

        /** @brief A fresh code verifier: 64 characters of base64url over 48 random bytes (RFC 7636 allows 43..128). */
        Result<std::string> MakeVerifier();

        /** @brief The S256 challenge: base64url(SHA-256(ASCII verifier)), no padding. */
        std::string ChallengeS256(std::string_view Verifier);

        /** @brief A fresh `state` value (CSRF binding of the redirect): 43 characters over 32 random bytes. */
        Result<std::string> MakeState();

        /** @brief True if Verifier is 43..128 characters of [A-Za-z0-9-._~]. */
        bool IsValidVerifier(std::string_view Verifier);

        /** @brief Constant-time comparison of two equal-length strings (the state check). */
        bool ConstantTimeEquals(std::string_view A, std::string_view B);

        /** @brief application/x-www-form-urlencoded / RFC 3986 percent-encoding of one value. */
        std::string FormEncode(std::string_view Value);
        /** @brief Decodes percent-encoding and '+' (query strings). Invalid escapes are kept literally. */
        std::string FormDecode(std::string_view Value);
    } // namespace Pkce
} // namespace unsignedhx
