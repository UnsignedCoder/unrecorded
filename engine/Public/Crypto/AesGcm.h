#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief AES-256-GCM: Windows CNG on the desktop, OpenSSL libcrypto EVP on POSIX/Android
     *        (ADR-0248, ADR-0251).
     *
     * Seal returns ciphertext||tag(16). Open verifies the tag before returning any
     * plaintext, and fails with CryptoError on any modification of the ciphertext, nonce,
     * AAD or tag.
     *
     * @warning Never reuse a (key, nonce) pair. Callers derive unique nonces (EncryptedFile:
     *          per-file random prefix + chunk index).
     * @note Thread-safe: CNG shares one key handle (it allows concurrent use); libcrypto makes a
     *       context per call.
     */
    class AesGcm {
    public:
        static constexpr std::size_t KeyBytes = 32;
        static constexpr std::size_t NonceBytes = 12;
        static constexpr std::size_t TagBytes = 16;

        /** @brief Creates a cipher for a 32-byte key. */
        static Result<AesGcm> Create(std::span<const std::uint8_t> Key);

        AesGcm(AesGcm&&) noexcept;
        AesGcm& operator=(AesGcm&&) noexcept;
        ~AesGcm();

        Result<std::vector<std::uint8_t>> Seal(std::span<const std::uint8_t> Nonce, std::span<const std::uint8_t> Aad,
                                               std::span<const std::uint8_t> Plaintext) const;
        Result<std::vector<std::uint8_t>> Open(std::span<const std::uint8_t> Nonce, std::span<const std::uint8_t> Aad,
                                               std::span<const std::uint8_t> SealedData) const;

        /**
         * @brief Cryptographically random bytes (the OS CSPRNG: BCryptGenRandom, getrandom).
         * @param Count Number of bytes.
         * @return The bytes, or CryptoError if the RNG fails. Callers must not fall back to
         *         zeroed or predictable bytes: a key or nonce from a failed RNG is worse than none.
         */
        static Result<std::vector<std::uint8_t>> RandomBytes(std::size_t Count);

    private:
        AesGcm() = default;
        struct Impl;
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
