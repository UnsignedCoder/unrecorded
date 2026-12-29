#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "engine/Public/Core/Result.h"

namespace unsignedhx::SecureMemory {
    /**
     * @brief Overwrites Size bytes at Data with zeros in a way the optimiser can't drop
     *        (key material, plaintext secrets). Windows: `SecureZeroMemory`; POSIX: volatile
     *        stores plus a compiler barrier (bionic's `explicit_bzero` needs API 34).
     */
    void Zero(void* Data, std::size_t Size) noexcept;

    /**
     * @brief Fills Out from the operating system's CSPRNG. Windows: `BCryptGenRandom` (system
     *        preferred RNG); POSIX: `getrandom(2)` (bionic API 28+, glibc 2.25+), retried on EINTR.
     * @return ErrorCode::CryptoError if the generator fails (never a partial fill reported as success).
     */
    Result<void> Random(std::span<std::uint8_t> Out);
} // namespace unsignedhx::SecureMemory
