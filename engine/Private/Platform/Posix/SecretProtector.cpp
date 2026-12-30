#include "engine/Public/Crypto/SecretProtector.h"

// POSIX half of SecretProtector (ADR-0251). STUB until 14.1.2: Android seals secrets with the
// Keystore through IAndroidHost (`UNRA` envelope, PLATFORM_ANDROID.md "Storage and secrets"),
// which needs the host passed in. Until then every call fails closed: nothing is ever written
// unprotected, and callers treat it like an unreadable blob (signed out, no Jam key).

namespace unsignedhx {

namespace {
    Error NotYet() { return Error{ErrorCode::CryptoError, "secret storage is not available on this platform yet (Keystore, 14.1.2)"}; }
} // namespace

SecretProtector::SecretProtector(const std::string_view InEntropy, SecretProtectorOptions InOptions) : Entropy(InEntropy), Options(std::move(InOptions)) {}

Result<std::vector<std::uint8_t>> SecretProtector::Protect(std::span<const std::uint8_t>, std::string_view) const { return std::unexpected(NotYet()); }

Result<SecretProtector::Unprotected> SecretProtector::Unprotect(std::span<const std::uint8_t>) const { return std::unexpected(NotYet()); }

bool SecretProtector::WillUseTpm() const { return false; }

SecretFormat SecretProtector::DetectFormat(std::span<const std::uint8_t>) { return SecretFormat::Unknown; }

std::string SecretProtector::DefaultKeyName() { return {}; }

Result<void> SecretProtector::DeleteTpmKey(const std::string&) { return {}; }

} // namespace unsignedhx
