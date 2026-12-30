#include "engine/Public/Crypto/Hash.h"

#include "engine/Public/Crypto/SecureMemory.h"

// The portable half of Hash: the string overloads, HKDF (RFC 5869) over the platform's
// HmacSha256, and hex. Sha1/Sha256/Sha512/HmacSha256 are per platform (ADR-0251).

namespace unsignedhx::Hash {

namespace {
    std::span<const std::uint8_t> AsBytes(const std::string_view Text) {
        return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()};
    }
} // namespace

std::array<std::uint8_t, 20> Sha1(const std::string_view Text) { return Sha1(AsBytes(Text)); }
std::array<std::uint8_t, 32> Sha256(const std::string_view Text) { return Sha256(AsBytes(Text)); }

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
            SecureMemory::Zero(Prk->data(), Prk->size());
            SecureMemory::Zero(Previous.data(), Previous.size());
            SecureMemory::Zero(Out.data(), Out.size()); // the key stream derived so far
            if (!Block.empty()) {
                SecureMemory::Zero(Block.data(), Block.size());
            }
            return std::unexpected(T.error());
        }
        Previous = *T;
        bHavePrevious = true;
        Out.insert(Out.end(), Previous.begin(), Previous.end());
    }
    // The bytes past Length are key stream too: wipe them before resize leaves them in the
    // buffer's unused capacity, where they'd stay until it is freed (ADR-0238).
    SecureMemory::Zero(Out.data() + Length, Out.size() - Length);
    Out.resize(Length);
    SecureMemory::Zero(Prk->data(), Prk->size());
    SecureMemory::Zero(Previous.data(), Previous.size());
    if (!Block.empty()) {
        SecureMemory::Zero(Block.data(), Block.size());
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
