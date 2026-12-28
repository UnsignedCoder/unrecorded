#include "engine/Public/Crypto/Hash.h"

#include <cstdlib>

#include <windows.h>
#include <bcrypt.h>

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

    std::span<const std::uint8_t> AsBytes(const std::string_view Text) {
        return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()};
    }
} // namespace

std::array<std::uint8_t, 20> Sha1(const std::span<const std::uint8_t> Data) { return Digest<20>(BCRYPT_SHA1_ALG_HANDLE, Data); }
std::array<std::uint8_t, 32> Sha256(const std::span<const std::uint8_t> Data) { return Digest<32>(BCRYPT_SHA256_ALG_HANDLE, Data); }
std::array<std::uint8_t, 64> Sha512(const std::span<const std::uint8_t> Data) { return Digest<64>(BCRYPT_SHA512_ALG_HANDLE, Data); }
std::array<std::uint8_t, 20> Sha1(const std::string_view Text) { return Sha1(AsBytes(Text)); }
std::array<std::uint8_t, 32> Sha256(const std::string_view Text) { return Sha256(AsBytes(Text)); }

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

Result<std::vector<std::uint8_t>> HkdfSha256(const std::span<const std::uint8_t> Ikm, const std::span<const std::uint8_t> Salt, const std::string_view Info,
                                             const std::size_t Length) {
    if (Length == 0 || Length > 255 * 32) {
        return MakeError(ErrorCode::InvalidArgument, "HKDF length out of range");
    }
    const std::array<std::uint8_t, 32> ZeroSalt{};
    Result<std::array<std::uint8_t, 32>> Prk = HmacSha256(Salt.empty() ? std::span<const std::uint8_t>(ZeroSalt) : Salt, Ikm);
    if (!Prk) {
        return std::unexpected(Prk.error());
    }
    std::vector<std::uint8_t> Out;
    Out.reserve(Length + 32);
    std::vector<std::uint8_t> Block;
    std::array<std::uint8_t, 32> Previous{};
    bool bHavePrevious = false;
    for (std::uint8_t Counter = 1; Out.size() < Length; ++Counter) {
        Block.clear();
        if (bHavePrevious) {
            Block.insert(Block.end(), Previous.begin(), Previous.end());
        }
        Block.insert(Block.end(), Info.begin(), Info.end());
        Block.push_back(Counter);
        Result<std::array<std::uint8_t, 32>> T = HmacSha256(*Prk, Block);
        if (!T) {
            SecureZeroMemory(Prk->data(), Prk->size());
            SecureZeroMemory(Previous.data(), Previous.size());
            SecureZeroMemory(Out.data(), Out.size()); // the key stream derived so far
            if (!Block.empty()) {
                SecureZeroMemory(Block.data(), Block.size());
            }
            return std::unexpected(T.error());
        }
        Previous = *T;
        bHavePrevious = true;
        Out.insert(Out.end(), Previous.begin(), Previous.end());
    }
    // The bytes past Length are key stream too: wipe them before resize leaves them in the
    // buffer's unused capacity, where they'd stay until it is freed (ADR-0238).
    SecureZeroMemory(Out.data() + Length, Out.size() - Length);
    Out.resize(Length);
    SecureZeroMemory(Prk->data(), Prk->size());
    SecureZeroMemory(Previous.data(), Previous.size());
    if (!Block.empty()) {
        SecureZeroMemory(Block.data(), Block.size());
    }
    return Out;
}

std::string ToHex(const std::span<const std::uint8_t> Bytes) {
    static constexpr char Digits[] = "0123456789abcdef";
    std::string Out;
    Out.reserve(Bytes.size() * 2);
    for (const std::uint8_t Byte : Bytes) {
        Out += Digits[Byte >> 4];
        Out += Digits[Byte & 0x0F];
    }
    return Out;
}

} // namespace unsignedhx::Hash
