#include "engine/Public/Crypto/AesGcm.h"

#include <algorithm>
#include <format>

#include <windows.h>
#include <bcrypt.h>

namespace unsignedhx {

namespace {
    /**
     * CNG takes ULONG (32-bit) lengths: a larger span would be truncated by the cast and only a
     * prefix sealed or authenticated, silently (ADR-0238). Refused instead.
     */
    bool FitsUlong(const std::size_t Bytes) { return Bytes <= 0xFFFF'FFFFull; }
} // namespace

struct AesGcm::Impl {
    BCRYPT_KEY_HANDLE Key = nullptr;
    ~Impl() {
        if (Key) {
            BCryptDestroyKey(Key);
        }
    }
};

AesGcm::AesGcm(AesGcm&&) noexcept = default;
AesGcm& AesGcm::operator=(AesGcm&&) noexcept = default;
AesGcm::~AesGcm() = default;

Result<AesGcm> AesGcm::Create(const std::span<const std::uint8_t> Key) {
    if (Key.size() != KeyBytes) {
        return MakeError(ErrorCode::InvalidArgument, "AES-256 key must be 32 bytes");
    }
    // The AES-GCM pseudo-handle (Windows 10+) needs no open/close and is thread-safe.
    AesGcm Cipher;
    Cipher.Pimpl = std::make_unique<Impl>();
    const NTSTATUS Status = BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &Cipher.Pimpl->Key, nullptr, 0,
                                                       const_cast<PUCHAR>(Key.data()), static_cast<ULONG>(Key.size()), 0);
    if (!BCRYPT_SUCCESS(Status)) {
        return MakeError(ErrorCode::CryptoError, std::format("BCryptGenerateSymmetricKey failed 0x{:08x}", static_cast<unsigned>(Status)));
    }
    return Cipher;
}

Result<std::vector<std::uint8_t>> AesGcm::Seal(const std::span<const std::uint8_t> Nonce, const std::span<const std::uint8_t> Aad,
                                               const std::span<const std::uint8_t> Plaintext) const {
    if (Nonce.size() != NonceBytes) {
        return MakeError(ErrorCode::InvalidArgument, "GCM nonce must be 12 bytes");
    }
    if (!FitsUlong(Aad.size()) || !FitsUlong(Plaintext.size())) {
        return MakeError(ErrorCode::InvalidArgument, "AES-GCM input over 4 GiB");
    }
    std::vector<std::uint8_t> Out(Plaintext.size() + TagBytes);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO Info;
    BCRYPT_INIT_AUTH_MODE_INFO(Info);
    Info.pbNonce = const_cast<PUCHAR>(Nonce.data());
    Info.cbNonce = static_cast<ULONG>(Nonce.size());
    Info.pbAuthData = const_cast<PUCHAR>(Aad.data());
    Info.cbAuthData = static_cast<ULONG>(Aad.size());
    Info.pbTag = Out.data() + Plaintext.size();
    Info.cbTag = TagBytes;
    ULONG Written = 0;
    const NTSTATUS Status = BCryptEncrypt(Pimpl->Key, const_cast<PUCHAR>(Plaintext.data()), static_cast<ULONG>(Plaintext.size()), &Info,
                                          nullptr, 0, Out.data(), static_cast<ULONG>(Plaintext.size()), &Written, 0);
    if (!BCRYPT_SUCCESS(Status)) {
        return MakeError(ErrorCode::CryptoError, std::format("AES-GCM encrypt failed 0x{:08x}", static_cast<unsigned>(Status)));
    }
    return Out;
}

Result<std::vector<std::uint8_t>> AesGcm::Open(const std::span<const std::uint8_t> Nonce, const std::span<const std::uint8_t> Aad,
                                               const std::span<const std::uint8_t> SealedData) const {
    if (Nonce.size() != NonceBytes || SealedData.size() < TagBytes) {
        return MakeError(ErrorCode::CryptoError, "sealed data malformed");
    }
    if (!FitsUlong(Aad.size()) || !FitsUlong(SealedData.size() - TagBytes)) {
        return MakeError(ErrorCode::InvalidArgument, "AES-GCM input over 4 GiB");
    }
    const std::size_t CipherBytes = SealedData.size() - TagBytes;
    // Never a null output buffer: with pbOutput == nullptr BCryptDecrypt only reports the size
    // and returns success without checking the tag, which let a tampered empty message open.
    std::vector<std::uint8_t> Out(std::max<std::size_t>(CipherBytes, 1));
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO Info;
    BCRYPT_INIT_AUTH_MODE_INFO(Info);
    Info.pbNonce = const_cast<PUCHAR>(Nonce.data());
    Info.cbNonce = static_cast<ULONG>(Nonce.size());
    Info.pbAuthData = const_cast<PUCHAR>(Aad.data());
    Info.cbAuthData = static_cast<ULONG>(Aad.size());
    Info.pbTag = const_cast<PUCHAR>(SealedData.data() + CipherBytes);
    Info.cbTag = TagBytes;
    ULONG Written = 0;
    const NTSTATUS Status = BCryptDecrypt(Pimpl->Key, const_cast<PUCHAR>(SealedData.data()), static_cast<ULONG>(CipherBytes), &Info, nullptr,
                                          0, Out.data(), static_cast<ULONG>(Out.size()), &Written, 0);
    if (!BCRYPT_SUCCESS(Status) || Written != CipherBytes) {
        SecureZeroMemory(Out.data(), Out.size());
        return MakeError(ErrorCode::CryptoError, "authentication failed (tampered or wrong key)");
    }
    Out.resize(CipherBytes);
    return Out;
}

Result<std::vector<std::uint8_t>> AesGcm::RandomBytes(const std::size_t Count) {
    if (!FitsUlong(Count)) {
        return MakeError(ErrorCode::InvalidArgument, "random request too large");
    }
    std::vector<std::uint8_t> Out(Count);
    const NTSTATUS Status = BCryptGenRandom(nullptr, Out.data(), static_cast<ULONG>(Out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(Status)) {
        return MakeError(ErrorCode::CryptoError, std::format("BCryptGenRandom failed 0x{:08x}", static_cast<unsigned>(Status)));
    }
    return Out;
}

} // namespace unsignedhx
