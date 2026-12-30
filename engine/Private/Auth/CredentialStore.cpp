#include "engine/Public/Auth/CredentialStore.h"

#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/SecureMemory.h"

namespace unsignedhx {

namespace {
    // App-specific DPAPI entropy. Not a secret (the source is public); it stops unrelated
    // apps that blindly call CryptUnprotectData from decrypting our blob. Kept at its old
    // `ytm-desktop` text: changing it would orphan every existing file (ADR-0082).
    constexpr char Entropy[] = "unsignedhx.ytm-desktop.cookies.v1";

    void Wipe(std::string& Text) {
        if (!Text.empty()) {
            SecureMemory::Zero(Text.data(), Text.size());
        }
        Text.clear();
    }

    void Wipe(std::vector<std::uint8_t>& Bytes) {
        if (!Bytes.empty()) {
            SecureMemory::Zero(Bytes.data(), Bytes.size());
        }
        Bytes.clear();
    }
} // namespace

CredentialStore::CredentialStore(std::filesystem::path InFilePath, SecretProtectorOptions InProtection)
    : FilePath(std::move(InFilePath)), Protector(Entropy, std::move(InProtection)) {}

bool CredentialStore::Exists() const {
    std::error_code Ec;
    return std::filesystem::exists(FilePath, Ec);
}

Result<void> CredentialStore::Save(const CookieJar& Jar) const {
    std::string Plain = Jar.ToJson().dump();
    Result<std::vector<std::uint8_t>> Blob = Protector.Protect(std::span(reinterpret_cast<const std::uint8_t*>(Plain.data()), Plain.size()), "ytm-desktop session");
    Wipe(Plain);
    if (!Blob) {
        return std::unexpected(Blob.error());
    }
    // Durable and link-safe (temp + flush + rename by handle, SafeFs; M0-10).
    if (Result<void> Written = WriteFileAtomic(FilePath, *Blob); !Written) {
        return MakeError(ErrorCode::IoError, "CredentialStore: cannot replace credential file: " + Written.error().Message);
    }
    const SecretFormat Format = SecretProtector::DetectFormat(*Blob);
    YTM_LOG(LogAuth, Info, "Saved {} session cookies ({})", Jar.Size(),
            Format == SecretFormat::TpmWrapped        ? "DPAPI + TPM-wrapped"
            : Format == SecretFormat::KeystoreWrapped ? "Keystore-sealed"
                                                      : "DPAPI-encrypted; no usable TPM");
    return {};
}

Result<CookieJar> CredentialStore::Load() const {
    if (!Exists()) {
        return MakeError(ErrorCode::NotSignedIn, "no stored session");
    }
    std::ifstream File(FilePath, std::ios::binary);
    std::vector<std::uint8_t> Blob((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    File.close();
    if (Blob.empty() || Blob.size() > 4 * 1024 * 1024) {
        return MakeError(ErrorCode::CryptoError, "credential file is empty or implausibly large");
    }

    Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(Blob);
    if (!Opened && Opened.error().Code == ErrorCode::KeyLost) {
        // Lost-key path (ADR-0287): the platform key that sealed the session is gone for good
        // (Android factory reset, restore to a new phone, OEM bug). Treat it as signed out and
        // delete the blob, so it isn't retried on every start. The reason, never the data, is logged.
        YTM_LOG(LogAuth, Warning, "Stored session's key is gone ({}); signed out", Opened.error().Message);
        (void)Clear();
        return MakeError(ErrorCode::NotSignedIn, "stored session's key is gone; signed out");
    }
    if (!Opened) {
        return MakeError(Opened.error().Code, "cannot decrypt stored session: " + Opened.error().Message);
    }
    std::string Plain(reinterpret_cast<const char*>(Opened->Plain.data()), Opened->Plain.size());
    Wipe(Opened->Plain);

    Result<nlohmann::json> Parsed = ParseJson(Plain, JsonLimits{.MaxDepth = 4, .MaxBytes = 1024 * 1024});
    Wipe(Plain);
    if (!Parsed) {
        return MakeError(ErrorCode::CryptoError, "stored session is corrupt");
    }
    Result<CookieJar> Jar = CookieJar::FromJson(*Parsed);
    // Migration (ADR-0140): a pre-TPM DPAPI-only blob is re-protected once a TPM is usable. The
    // new blob is written before the old one is replaced, so a failure keeps the old file.
    if (Jar && Opened->Format == SecretFormat::DpapiOnly && Protector.WillUseTpm()) {
        if (Result<void> Saved = Save(*Jar); Saved) {
            YTM_LOG(LogAuth, Info, "Stored session migrated to TPM-wrapped protection");
        } else {
            YTM_LOG(LogAuth, Warning, "Couldn't migrate the stored session to TPM protection: {}", Saved.error().ToString());
        }
    }
    return Jar;
}

Result<void> CredentialStore::Clear() const {
    std::error_code Ec;
    std::filesystem::remove(FilePath, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "cannot delete stored session: " + Ec.message());
    }
    YTM_LOG(LogAuth, Info, "Stored session cleared");
    return {};
}
} // namespace unsignedhx
