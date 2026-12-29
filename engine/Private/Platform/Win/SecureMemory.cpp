#include "engine/Public/Crypto/SecureMemory.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <format>

// Windows half of SecureMemory (ADR-0251). POSIX: Private/Platform/Posix/SecureMemory.cpp.

namespace unsignedhx::SecureMemory {

void Zero(void* const Data, const std::size_t Size) noexcept {
    if (Data != nullptr && Size > 0) {
        SecureZeroMemory(Data, Size);
    }
}

Result<void> Random(const std::span<std::uint8_t> Out) {
    std::size_t Done = 0;
    while (Done < Out.size()) {
        const ULONG Chunk = static_cast<ULONG>(std::min<std::size_t>(Out.size() - Done, 1u << 30));
        const NTSTATUS Status = BCryptGenRandom(nullptr, Out.data() + Done, Chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!BCRYPT_SUCCESS(Status)) {
            return MakeError(ErrorCode::CryptoError, std::format("the system random number generator failed (0x{:08x})", static_cast<unsigned>(Status)));
        }
        Done += Chunk;
    }
    return {};
}

} // namespace unsignedhx::SecureMemory
