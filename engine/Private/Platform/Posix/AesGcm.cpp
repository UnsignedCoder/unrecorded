#include "engine/Public/Crypto/AesGcm.h"

#include <algorithm>
#include <array>
#include <climits>

#include <openssl/evp.h>

#include "engine/Public/Crypto/SecureMemory.h"

// POSIX half of AesGcm (ADR-0251): OpenSSL libcrypto EVP AES-256-GCM (3.5 LTS on Android,
// ADR-0248). Same contract as Platform/Win/AesGcm.cpp: ciphertext||tag(16), tag checked
// before any plaintext is returned. A context per call keeps it thread-safe.

namespace unsignedhx {

namespace {
    /** EVP takes int lengths: data goes through in pieces of at most this. */
    constexpr std::size_t PieceBytes = std::size_t{1} << 30;

    struct CtxDeleter {
        void operator()(EVP_CIPHER_CTX* Ctx) const { EVP_CIPHER_CTX_free(Ctx); }
    };
    using CtxPtr = std::unique_ptr<EVP_CIPHER_CTX, CtxDeleter>;

    /**
     * Same 4 GiB limit as the CNG half (ADR-0238), which can't take more: EVP could, in pieces,
     * but the engine never seals that much and both platforms must answer alike.
     */
    bool FitsU32(const std::size_t Bytes) { return Bytes <= 0xFFFF'FFFFull; }

    /** Feeds AAD (Out null) or data through EncryptUpdate/DecryptUpdate in int-sized pieces. */
    template <typename UpdateFn>
    bool Feed(EVP_CIPHER_CTX* Ctx, UpdateFn Update, std::uint8_t* Out, const std::span<const std::uint8_t> In) {
        for (std::size_t Offset = 0; Offset < In.size(); Offset += PieceBytes) {
            const int Piece = static_cast<int>(std::min(PieceBytes, In.size() - Offset));
            int Written = 0;
            if (Update(Ctx, Out ? Out + Offset : nullptr, &Written, In.data() + Offset, Piece) != 1 || (Out && Written != Piece)) {
                return false;
            }
        }
        return true;
    }
} // namespace

struct AesGcm::Impl {
    std::array<std::uint8_t, KeyBytes> Key{};
    ~Impl() { SecureMemory::Zero(Key.data(), Key.size()); }
};

AesGcm::AesGcm(AesGcm&&) noexcept = default;
AesGcm& AesGcm::operator=(AesGcm&&) noexcept = default;
AesGcm::~AesGcm() = default;

Result<AesGcm> AesGcm::Create(const std::span<const std::uint8_t> Key) {
    if (Key.size() != KeyBytes) {
        return MakeError(ErrorCode::InvalidArgument, "AES-256 key must be 32 bytes");
    }
    AesGcm Cipher;
    Cipher.Pimpl = std::make_unique<Impl>();
    std::copy(Key.begin(), Key.end(), Cipher.Pimpl->Key.begin());
    return Cipher;
}

Result<std::vector<std::uint8_t>> AesGcm::Seal(const std::span<const std::uint8_t> Nonce, const std::span<const std::uint8_t> Aad,
                                               const std::span<const std::uint8_t> Plaintext) const {
    if (Nonce.size() != NonceBytes) {
        return MakeError(ErrorCode::InvalidArgument, "GCM nonce must be 12 bytes");
    }
    if (!FitsU32(Aad.size()) || !FitsU32(Plaintext.size())) {
        return MakeError(ErrorCode::InvalidArgument, "AES-GCM input over 4 GiB");
    }
    CtxPtr Ctx(EVP_CIPHER_CTX_new());
    std::vector<std::uint8_t> Out(Plaintext.size() + TagBytes);
    int Final = 0;
    const bool bOk = Ctx && EVP_EncryptInit_ex(Ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                     EVP_CIPHER_CTX_ctrl(Ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(NonceBytes), nullptr) == 1 &&
                     EVP_EncryptInit_ex(Ctx.get(), nullptr, nullptr, Pimpl->Key.data(), Nonce.data()) == 1 &&
                     Feed(Ctx.get(), EVP_EncryptUpdate, nullptr, Aad) && Feed(Ctx.get(), EVP_EncryptUpdate, Out.data(), Plaintext) &&
                     EVP_EncryptFinal_ex(Ctx.get(), Out.data() + Plaintext.size(), &Final) == 1 &&
                     EVP_CIPHER_CTX_ctrl(Ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(TagBytes), Out.data() + Plaintext.size()) == 1;
    if (!bOk) {
        SecureMemory::Zero(Out.data(), Out.size());
        return MakeError(ErrorCode::CryptoError, "AES-GCM encrypt failed");
    }
    return Out;
}

Result<std::vector<std::uint8_t>> AesGcm::Open(const std::span<const std::uint8_t> Nonce, const std::span<const std::uint8_t> Aad,
                                               const std::span<const std::uint8_t> SealedData) const {
    if (Nonce.size() != NonceBytes || SealedData.size() < TagBytes) {
        return MakeError(ErrorCode::CryptoError, "sealed data malformed");
    }
    if (!FitsU32(Aad.size()) || !FitsU32(SealedData.size() - TagBytes)) {
        return MakeError(ErrorCode::InvalidArgument, "AES-GCM input over 4 GiB");
    }
    const std::size_t CipherBytes = SealedData.size() - TagBytes;
    std::array<std::uint8_t, TagBytes> Tag{};
    std::copy(SealedData.begin() + static_cast<std::ptrdiff_t>(CipherBytes), SealedData.end(), Tag.begin());
    CtxPtr Ctx(EVP_CIPHER_CTX_new());
    std::vector<std::uint8_t> Out(CipherBytes);
    std::array<std::uint8_t, 16> FinalBlock{};
    int Final = 0;
    const bool bOk = Ctx && EVP_DecryptInit_ex(Ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                     EVP_CIPHER_CTX_ctrl(Ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(NonceBytes), nullptr) == 1 &&
                     EVP_DecryptInit_ex(Ctx.get(), nullptr, nullptr, Pimpl->Key.data(), Nonce.data()) == 1 &&
                     Feed(Ctx.get(), EVP_DecryptUpdate, nullptr, Aad) && Feed(Ctx.get(), EVP_DecryptUpdate, Out.data(), SealedData.first(CipherBytes)) &&
                     EVP_CIPHER_CTX_ctrl(Ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(TagBytes), Tag.data()) == 1 &&
                     EVP_DecryptFinal_ex(Ctx.get(), FinalBlock.data(), &Final) == 1;
    if (!bOk) {
        SecureMemory::Zero(Out.data(), Out.size());
        return MakeError(ErrorCode::CryptoError, "authentication failed (tampered or wrong key)");
    }
    return Out;
}

Result<std::vector<std::uint8_t>> AesGcm::RandomBytes(const std::size_t Count) {
    std::vector<std::uint8_t> Out(Count);
    if (Result<void> Filled = SecureMemory::Random(Out); !Filled) {
        return std::unexpected(Filled.error());
    }
    return Out;
}

} // namespace unsignedhx
