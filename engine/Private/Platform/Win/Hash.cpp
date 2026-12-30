#include "engine/Public/Crypto/Hash.h"

#include <cstdlib>

#include <windows.h>
#include <bcrypt.h>

// Windows half of Hash (ADR-0251): the CNG primitives. HKDF, hex and the string overloads are
// portable (Private/Crypto/Hash.cpp); POSIX: Private/Platform/Posix/Hash.cpp (OpenSSL libcrypto).

namespace unsignedhx::Hash {

namespace {
    /** CNG lengths are ULONG: anything longer goes through in pieces of at most this. */
    constexpr std::size_t MaxPieceBytes = 0xFFFF'FFFFull;

    /**
     * CNG hash. BCRYPT_*_ALG_HANDLE pseudo-handles (Windows 10+) need no open/close. Input over
     * 4 GiB is fed in pieces (a plain ULONG cast hashed only the low 32 bits' worth). A failure
     * can't be reported through this signature and these algorithms are always present in CNG,
     * so it ends the process: a zero digest returned as if real would name, compare or verify
     * the wrong thing (ADR-0238).
     */
    template <std::size_t N>
    std::array<std::uint8_t, N> Digest(BCRYPT_ALG_HANDLE Algorithm, const std::span<const std::uint8_t> Data) {
        std::array<std::uint8_t, N> Out{};
        if (Data.size() <= MaxPieceBytes) {
            if (!BCRYPT_SUCCESS(BCryptHash(Algorithm, nullptr, 0, const_cast<PUCHAR>(Data.data()), static_cast<ULONG>(Data.size()), Out.data(),
                                           static_cast<ULONG>(Out.size())))) {
                std::abort();
            }
            return Out;
        }
        BCRYPT_HASH_HANDLE Hash = nullptr;
        if (!BCRYPT_SUCCESS(BCryptCreateHash(Algorithm, &Hash, nullptr, 0, nullptr, 0, 0))) {
            std::abort();
        }
        bool bOk = true;
        for (std::size_t Offset = 0; bOk && Offset < Data.size(); Offset += MaxPieceBytes) {
            const std::size_t Left = Data.size() - Offset;
            const std::size_t Piece = Left < MaxPieceBytes ? Left : MaxPieceBytes;
            bOk = BCRYPT_SUCCESS(BCryptHashData(Hash, const_cast<PUCHAR>(Data.data() + Offset), static_cast<ULONG>(Piece), 0));
        }
        bOk = bOk && BCRYPT_SUCCESS(BCryptFinishHash(Hash, Out.data(), static_cast<ULONG>(Out.size()), 0));
        BCryptDestroyHash(Hash);
        if (!bOk) {
            std::abort();
        }
        return Out;
    }
} // namespace

std::array<std::uint8_t, 20> Sha1(const std::span<const std::uint8_t> Data) { return Digest<20>(BCRYPT_SHA1_ALG_HANDLE, Data); }
std::array<std::uint8_t, 32> Sha256(const std::span<const std::uint8_t> Data) { return Digest<32>(BCRYPT_SHA256_ALG_HANDLE, Data); }
std::array<std::uint8_t, 64> Sha512(const std::span<const std::uint8_t> Data) { return Digest<64>(BCRYPT_SHA512_ALG_HANDLE, Data); }

Result<std::array<std::uint8_t, 32>> HmacSha256(const std::span<const std::uint8_t> Key, const std::span<const std::uint8_t> Data) {
    if (Key.size() > MaxPieceBytes || Data.size() > MaxPieceBytes) {
        return MakeError(ErrorCode::InvalidArgument, "HMAC input over 4 GiB"); // a ULONG cast would MAC a prefix
    }
    std::array<std::uint8_t, 32> Out{};
    const NTSTATUS Status = BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, const_cast<PUCHAR>(Key.data()), static_cast<ULONG>(Key.size()),
                                       const_cast<PUCHAR>(Data.data()), static_cast<ULONG>(Data.size()), Out.data(), static_cast<ULONG>(Out.size()));
    if (!BCRYPT_SUCCESS(Status)) {
        return MakeError(ErrorCode::CryptoError, "HMAC-SHA256 failed");
    }
    return Out;
}

} // namespace unsignedhx::Hash
