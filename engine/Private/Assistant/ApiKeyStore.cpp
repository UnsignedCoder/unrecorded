#include "engine/Public/Assistant/ApiKeyStore.h"

#include <algorithm>
#include <fstream>
#include <span>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    // DPAPI entropy (public, like the cookie store's): it stops unrelated programs that blindly
    // call CryptUnprotectData on our files from decrypting them.
    constexpr char Entropy[] = "unsignedhx.unrecorded.assistant-key.v1";

    /** Overwrites bytes the optimiser can't drop (no windows.h here). */
    void Wipe(void* Data, const std::size_t Size) {
        volatile unsigned char* P = static_cast<volatile unsigned char*>(Data);
        for (std::size_t I = 0; I < Size; ++I) {
            P[I] = 0;
        }
    }
} // namespace

ApiKeyStore::ApiKeyStore(std::filesystem::path InDirectory, SecretProtectorOptions InProtection)
    : Directory(std::move(InDirectory)), Protector(Entropy, std::move(InProtection)) {}

bool ApiKeyStore::IsValidProviderId(const std::string& ProviderId) {
    return !ProviderId.empty() && ProviderId.size() <= 32 &&
           std::ranges::all_of(ProviderId, [](const char C) { return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_'; });
}

void ApiKeyStore::WipeSecret(std::string& Secret) {
    if (!Secret.empty()) {
        Wipe(Secret.data(), Secret.size());
    }
    Secret.clear();
    Secret.shrink_to_fit();
}

std::filesystem::path ApiKeyStore::FileFor(const std::string& ProviderId) const {
    return Directory / (ProviderId + ".key");
}

Result<void> ApiKeyStore::Save(const std::string& ProviderId, const std::string& Key) {
    if (!IsValidProviderId(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown assistant provider");
    }
    std::string Trimmed = Key;
    const auto NotSpace = [](const unsigned char C) { return C != ' ' && C != '\t' && C != '\r' && C != '\n'; };
    Trimmed.erase(Trimmed.begin(), std::ranges::find_if(Trimmed, NotSpace));
    while (!Trimmed.empty() && !NotSpace(static_cast<unsigned char>(Trimmed.back()))) {
        Trimmed.pop_back();
    }
    // A key is an HTTP header value: printable ASCII only, so it can't inject header lines.
    const bool bPrintable = std::ranges::all_of(Trimmed, [](const char C) { return C > 0x20 && C < 0x7F; });
    if (Trimmed.empty() || Trimmed.size() > 512 || !bPrintable) {
        WipeSecret(Trimmed);
        return MakeError(ErrorCode::InvalidArgument, "that doesn't look like an API key");
    }
    Result<std::vector<std::uint8_t>> Blob =
        Protector.Protect(std::span(reinterpret_cast<const std::uint8_t*>(Trimmed.data()), Trimmed.size()), L"Unrecorded assistant key");
    WipeSecret(Trimmed);
    if (!Blob) {
        return std::unexpected(Blob.error());
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    return WriteFileAtomic(FileFor(ProviderId), *Blob); // SafeFs-backed replace (ADR-0141)
}

Result<std::string> ApiKeyStore::Load(const std::string& ProviderId) const {
    if (!IsValidProviderId(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown assistant provider");
    }
    std::vector<std::uint8_t> Blob;
    {
        std::scoped_lock Lock(Mutex);
        std::ifstream File(FileFor(ProviderId), std::ios::binary);
        if (!File) {
            return MakeError(ErrorCode::NotFound, "no API key stored for this provider");
        }
        Blob.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
    }
    if (Blob.empty() || Blob.size() > 64 * 1024) {
        return MakeError(ErrorCode::CryptoError, "the stored API key is unreadable");
    }
    Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(Blob);
    if (!Opened) {
        return MakeError(Opened.error().Code, "the stored API key can't be decrypted (another Windows user or machine?)");
    }
    std::string Key(reinterpret_cast<const char*>(Opened->Plain.data()), Opened->Plain.size());
    Wipe(Opened->Plain.data(), Opened->Plain.size());
    if (Opened->Format == SecretFormat::DpapiOnly && Protector.WillUseTpm()) {
        // Upgrade an older DPAPI-only key file to the TPM-wrapped format (ADR-0140).
        if (Result<std::vector<std::uint8_t>> Rewrapped = Protector.Protect(std::span(reinterpret_cast<const std::uint8_t*>(Key.data()), Key.size()),
                                                                             L"Unrecorded assistant key");
            Rewrapped) {
            std::scoped_lock Lock(Mutex);
            (void)WriteFileAtomic(FileFor(ProviderId), *Rewrapped);
        }
    }
    return Key;
}

bool ApiKeyStore::HasKey(const std::string& ProviderId) const {
    if (!IsValidProviderId(ProviderId)) {
        return false;
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    return std::filesystem::exists(FileFor(ProviderId), Ec);
}

Result<void> ApiKeyStore::Remove(const std::string& ProviderId) {
    if (!IsValidProviderId(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown assistant provider");
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::remove(FileFor(ProviderId), Ec);
    return Ec ? MakeError(ErrorCode::IoError, "couldn't delete the API key") : Result<void>{};
}

} // namespace unsignedhx
