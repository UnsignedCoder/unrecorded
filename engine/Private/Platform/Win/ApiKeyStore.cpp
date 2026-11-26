#include "engine/Public/Assistant/ApiKeyStore.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <span>

#include <windows.h>
#include <dpapi.h>

#include "engine/Public/Core/AtomicFile.h"

namespace unsignedhx {

namespace {
    // App-specific DPAPI entropy (public, like the cookie store's): it stops unrelated programs
    // that blindly call CryptUnprotectData on our files from decrypting them.
    constexpr char Entropy[] = "unsignedhx.unrecorded.assistant-key.v1";

    DATA_BLOB EntropyBlob() {
        return DATA_BLOB{static_cast<DWORD>(sizeof(Entropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy))};
    }
} // namespace

ApiKeyStore::ApiKeyStore(std::filesystem::path InDirectory) : Directory(std::move(InDirectory)) {}

bool ApiKeyStore::IsValidProviderId(const std::string& ProviderId) {
    return !ProviderId.empty() && ProviderId.size() <= 32 &&
           std::ranges::all_of(ProviderId, [](const char C) { return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_'; });
}

void ApiKeyStore::WipeSecret(std::string& Secret) {
    if (!Secret.empty()) {
        SecureZeroMemory(Secret.data(), Secret.size());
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
    DATA_BLOB Input{static_cast<DWORD>(Trimmed.size()), reinterpret_cast<BYTE*>(Trimmed.data())};
    DATA_BLOB Entr = EntropyBlob();
    DATA_BLOB Output{};
    const BOOL bOk = CryptProtectData(&Input, L"Unrecorded assistant key", &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output);
    WipeSecret(Trimmed);
    if (!bOk) {
        return MakeError(ErrorCode::CryptoError, std::format("CryptProtectData failed ({})", GetLastError()));
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    Result<void> Written = WriteFileAtomic(FileFor(ProviderId), std::span<const std::uint8_t>(Output.pbData, Output.cbData));
    LocalFree(Output.pbData);
    return Written;
}

Result<std::string> ApiKeyStore::Load(const std::string& ProviderId) const {
    if (!IsValidProviderId(ProviderId)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown assistant provider");
    }
    std::string Blob;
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
    DATA_BLOB Input{static_cast<DWORD>(Blob.size()), reinterpret_cast<BYTE*>(Blob.data())};
    DATA_BLOB Entr = EntropyBlob();
    DATA_BLOB Output{};
    if (!CryptUnprotectData(&Input, nullptr, &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output)) {
        return MakeError(ErrorCode::CryptoError, "the stored API key can't be decrypted (another Windows user or machine?)");
    }
    std::string Key(reinterpret_cast<const char*>(Output.pbData), Output.cbData);
    SecureZeroMemory(Output.pbData, Output.cbData);
    LocalFree(Output.pbData);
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
