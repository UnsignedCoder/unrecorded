#include "engine/Public/Crypto/KeystoreEnvelope.h"

#include <algorithm>
#include <mutex>

namespace unsignedhx::KeystoreEnvelope {

namespace {
    constexpr std::uint8_t Magic[4] = {'U', 'N', 'R', 'A'};

    std::mutex HostMutex;
    std::shared_ptr<IAndroidHost> ProcessHost;

    /** `"UNRA" | version | purpose`: the AAD for both directions. */
    std::vector<std::uint8_t> MakeAad(const std::string_view Purpose) {
        std::vector<std::uint8_t> Aad(std::begin(Magic), std::end(Magic));
        Aad.push_back(Version);
        Aad.insert(Aad.end(), Purpose.begin(), Purpose.end());
        return Aad;
    }

    bool IsKnownLevel(const std::uint8_t Level) { return Level <= static_cast<std::uint8_t>(HostKeyLevel::StrongBox); }
} // namespace

bool LooksLike(const std::span<const std::uint8_t> Blob) {
    return Blob.size() >= HeaderBytes && std::equal(std::begin(Magic), std::end(Magic), Blob.begin()) && Blob[4] == Version;
}

Result<std::vector<std::uint8_t>> Seal(IAndroidHost& Host, const std::string_view KeyAlias, const std::string_view Purpose, const std::span<const std::uint8_t> Plain) {
    if (KeyAlias.empty() || Purpose.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "keystore envelope: empty key alias or purpose");
    }
    if (Plain.size() > MaxPlainBytes) {
        return MakeError(ErrorCode::InvalidArgument, "keystore envelope: secret too large");
    }
    const std::vector<std::uint8_t> Aad = MakeAad(Purpose);
    Result<HostSealed> Sealed = Host.Seal(KeyAlias, Plain, Aad);
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    if (Sealed->Iv.size() != IvBytes || Sealed->CiphertextWithTag.size() != Plain.size() + TagBytes ||
        !IsKnownLevel(static_cast<std::uint8_t>(Sealed->Level))) {
        return MakeError(ErrorCode::CryptoError, "keystore envelope: the keystore returned a malformed seal");
    }
    std::vector<std::uint8_t> Out(std::begin(Magic), std::end(Magic));
    Out.reserve(HeaderBytes + IvBytes + Sealed->CiphertextWithTag.size());
    Out.push_back(Version);
    Out.push_back(static_cast<std::uint8_t>(Sealed->Level));
    Out.insert(Out.end(), Sealed->Iv.begin(), Sealed->Iv.end());
    Out.insert(Out.end(), Sealed->CiphertextWithTag.begin(), Sealed->CiphertextWithTag.end());
    return Out;
}

Result<Opened> Open(IAndroidHost& Host, const std::string_view KeyAlias, const std::string_view Purpose, const std::span<const std::uint8_t> Blob) {
    if (KeyAlias.empty() || Purpose.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "keystore envelope: empty key alias or purpose");
    }
    if (!LooksLike(Blob)) {
        return MakeError(ErrorCode::CryptoError, "keystore envelope: not a UNRA v1 blob");
    }
    if (Blob.size() < HeaderBytes + IvBytes + TagBytes || Blob.size() > HeaderBytes + IvBytes + MaxPlainBytes + TagBytes) {
        return MakeError(ErrorCode::CryptoError, "keystore envelope: truncated or oversized blob");
    }
    const std::uint8_t Level = Blob[5];
    if (!IsKnownLevel(Level)) {
        return MakeError(ErrorCode::CryptoError, "keystore envelope: unknown key level");
    }
    const std::span<const std::uint8_t> Iv = Blob.subspan(HeaderBytes, IvBytes);
    const std::span<const std::uint8_t> Body = Blob.subspan(HeaderBytes + IvBytes);
    const std::vector<std::uint8_t> Aad = MakeAad(Purpose);
    Result<std::vector<std::uint8_t>> Plain = Host.Open(KeyAlias, Iv, Body, Aad);
    if (!Plain) {
        if (Plain.error().Code == ErrorCode::NotFound) {
            return MakeError(ErrorCode::KeyLost, "the keystore key is missing or was invalidated");
        }
        return std::unexpected(Plain.error());
    }
    return Opened{.Plain = std::move(*Plain), .Level = static_cast<HostKeyLevel>(Level)};
}

void SetProcessHost(std::shared_ptr<IAndroidHost> Host) {
    std::scoped_lock Lock(HostMutex);
    ProcessHost = std::move(Host);
}

std::shared_ptr<IAndroidHost> GetProcessHost() {
    std::scoped_lock Lock(HostMutex);
    return ProcessHost;
}

} // namespace unsignedhx::KeystoreEnvelope
