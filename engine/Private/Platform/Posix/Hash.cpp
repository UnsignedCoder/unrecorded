#include "engine/Public/Crypto/Hash.h"

#include <cstdlib>

#include <openssl/evp.h>
#include <openssl/hmac.h>

// POSIX half of Hash (ADR-0251): OpenSSL libcrypto (3.5 LTS on Android, ADR-0248). HKDF, hex and
// the string overloads are portable (Private/Crypto/Hash.cpp). Windows: Platform/Win/Hash.cpp.

namespace unsignedhx::Hash {

namespace {
    /**
     * One-shot digest. As on Windows, a failure can't be reported through this signature and
     * these algorithms are always present, so it ends the process rather than return a zero
     * digest that would name, compare or verify the wrong thing (ADR-0238). EVP_Digest takes
     * a size_t length, so large inputs need no splitting.
     */
    template <std::size_t N>
    std::array<std::uint8_t, N> Digest(const EVP_MD* Algorithm, const std::span<const std::uint8_t> Data) {
        std::array<std::uint8_t, N> Out{};
        unsigned int Written = 0;
        if (Algorithm == nullptr || EVP_Digest(Data.data(), Data.size(), Out.data(), &Written, Algorithm, nullptr) != 1 || Written != N) {
            std::abort();
        }
        return Out;
    }
} // namespace

std::array<std::uint8_t, 20> Sha1(const std::span<const std::uint8_t> Data) { return Digest<20>(EVP_sha1(), Data); }
std::array<std::uint8_t, 32> Sha256(const std::span<const std::uint8_t> Data) { return Digest<32>(EVP_sha256(), Data); }
std::array<std::uint8_t, 64> Sha512(const std::span<const std::uint8_t> Data) { return Digest<64>(EVP_sha512(), Data); }

Result<std::array<std::uint8_t, 32>> HmacSha256(const std::span<const std::uint8_t> Key, const std::span<const std::uint8_t> Data) {
    if (Key.size() > 0x7FFF'FFFFu) {
        return MakeError(ErrorCode::InvalidArgument, "HMAC key over 2 GiB"); // HMAC() takes an int key length
    }
    if (Data.size() > 0xFFFF'FFFFull) {
        return MakeError(ErrorCode::InvalidArgument, "HMAC input over 4 GiB"); // the CNG half's limit, so both platforms agree
    }
    std::array<std::uint8_t, 32> Out{};
    unsigned int Written = 0;
    static constexpr std::uint8_t NoKey = 0; // HMAC() wants a non-null pointer even for an empty key
    if (HMAC(EVP_sha256(), Key.empty() ? &NoKey : Key.data(), static_cast<int>(Key.size()), Data.data(), Data.size(), Out.data(), &Written) == nullptr ||
        Written != Out.size()) {
        return MakeError(ErrorCode::CryptoError, "HMAC-SHA256 failed");
    }
    return Out;
}

} // namespace unsignedhx::Hash
