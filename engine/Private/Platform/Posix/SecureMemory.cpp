#include "engine/Public/Crypto/SecureMemory.h"

#include <sys/random.h>

#include <cerrno>
#include <format>

// POSIX half of SecureMemory (ADR-0251). Windows: Private/Platform/Win/SecureMemory.cpp.

namespace unsignedhx::SecureMemory {

void Zero(void* const Data, const std::size_t Size) noexcept {
    if (Data == nullptr || Size == 0) {
        return;
    }
    volatile unsigned char* P = static_cast<volatile unsigned char*>(Data);
    for (std::size_t I = 0; I < Size; ++I) {
        P[I] = 0;
    }
    // The stores above are volatile; the barrier also stops them being reordered past later frees.
    __asm__ __volatile__("" : : "r"(Data) : "memory");
}

Result<void> Random(const std::span<std::uint8_t> Out) {
    std::size_t Done = 0;
    while (Done < Out.size()) {
        const ssize_t Got = getrandom(Out.data() + Done, Out.size() - Done, 0);
        if (Got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return MakeError(ErrorCode::CryptoError, std::format("the system random number generator failed (errno {})", errno));
        }
        Done += static_cast<std::size_t>(Got);
    }
    return {};
}

} // namespace unsignedhx::SecureMemory
