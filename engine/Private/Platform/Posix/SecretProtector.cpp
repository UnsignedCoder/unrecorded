#include "engine/Public/Crypto/SecretProtector.h"

#include <memory>

#include "engine/Public/Crypto/KeystoreEnvelope.h"

// POSIX half of SecretProtector (ADR-0251): Android seals secrets with the Keystore through the
// process's IAndroidHost (`UNRA` envelope, KeystoreEnvelope.h, PLATFORM_ANDROID.md "Storage and
// secrets", ADR-0287). There is no DPAPI and no TPM, so bUseTpm is ignored. Without a host
// (Engine::Create sets it; a POSIX desktop port would add its own store) every call fails closed:
// nothing is ever written unprotected, and callers treat it like an unreadable blob.

namespace unsignedhx {

namespace {
    Error NoHost() { return Error{ErrorCode::CryptoError, "secret storage is not available: no platform keystore"}; }
} // namespace

SecretProtector::SecretProtector(const std::string_view InEntropy, SecretProtectorOptions InOptions) : Entropy(InEntropy), Options(std::move(InOptions)) {
    if (Options.KeyName.empty()) {
        Options.KeyName = DefaultKeyName();
    }
}

Result<std::vector<std::uint8_t>> SecretProtector::Protect(const std::span<const std::uint8_t> Plain, std::string_view) const {
    const std::shared_ptr<IAndroidHost> Host = KeystoreEnvelope::GetProcessHost();
    if (!Host) {
        return std::unexpected(NoHost());
    }
    return KeystoreEnvelope::Seal(*Host, Options.KeyName, Entropy, Plain);
}

Result<SecretProtector::Unprotected> SecretProtector::Unprotect(const std::span<const std::uint8_t> Blob) const {
    if (DetectFormat(Blob) != SecretFormat::KeystoreWrapped) {
        return MakeError(ErrorCode::CryptoError, "not a keystore-sealed secret");
    }
    const std::shared_ptr<IAndroidHost> Host = KeystoreEnvelope::GetProcessHost();
    if (!Host) {
        return std::unexpected(NoHost());
    }
    Result<KeystoreEnvelope::Opened> Opened = KeystoreEnvelope::Open(*Host, Options.KeyName, Entropy, Blob);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    return Unprotected{.Plain = std::move(Opened->Plain), .Format = SecretFormat::KeystoreWrapped};
}

bool SecretProtector::WillUseTpm() const { return false; }

SecretFormat SecretProtector::DetectFormat(const std::span<const std::uint8_t> Blob) {
    return KeystoreEnvelope::LooksLike(Blob) ? SecretFormat::KeystoreWrapped : SecretFormat::Unknown;
}

std::string SecretProtector::DefaultKeyName() { return std::string(KeystoreEnvelope::DefaultKeyAlias); }

Result<void> SecretProtector::DeleteTpmKey(const std::string& Name) {
    // On Android "the TPM key" is the Keystore key: sign-out resets and tests delete it here.
    const std::shared_ptr<IAndroidHost> Host = KeystoreEnvelope::GetProcessHost();
    if (!Host) {
        return {};
    }
    return Host->DeleteKey(Name.empty() ? DefaultKeyName() : Name);
}

} // namespace unsignedhx
