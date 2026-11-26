#include "engine/Public/Auth/CredentialStore.h"

#include <fstream>
#include <vector>

#include <windows.h>
#include <dpapi.h>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    // App-specific DPAPI entropy. Not a secret (the source is public); it stops unrelated
    // apps that blindly call CryptUnprotectData from decrypting our blob.
    constexpr char Entropy[] = "unsignedhx.ytm-desktop.cookies.v1";

    DATA_BLOB EntropyBlob() {
        return DATA_BLOB{static_cast<DWORD>(sizeof(Entropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy))};
    }

    void Wipe(std::string& Text) {
        if (!Text.empty()) {
            SecureZeroMemory(Text.data(), Text.size());
        }
        Text.clear();
    }
} // namespace

CredentialStore::CredentialStore(std::filesystem::path InFilePath) : FilePath(std::move(InFilePath)) {}

bool CredentialStore::Exists() const {
    std::error_code Ec;
    return std::filesystem::exists(FilePath, Ec);
}

Result<void> CredentialStore::Save(const CookieJar& Jar) const {
    std::string Plain = Jar.ToJson().dump();
    DATA_BLOB Input{static_cast<DWORD>(Plain.size()), reinterpret_cast<BYTE*>(Plain.data())};
    DATA_BLOB Entr = EntropyBlob();
    DATA_BLOB Output{};
    const BOOL bOk = CryptProtectData(&Input, L"ytm-desktop session", &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output);
    Wipe(Plain);
    if (!bOk) {
        return MakeError(ErrorCode::CryptoError, std::format("CryptProtectData failed ({})", GetLastError()));
    }

    std::filesystem::path TempPath = FilePath;
    TempPath += ".tmp";
    {
        std::ofstream File(TempPath, std::ios::binary | std::ios::trunc);
        File.write(reinterpret_cast<const char*>(Output.pbData), Output.cbData);
        LocalFree(Output.pbData);
        if (!File) {
            return MakeError(ErrorCode::IoError, "CredentialStore: write failed");
        }
    }
    std::error_code Ec;
    std::filesystem::rename(TempPath, FilePath, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "CredentialStore: cannot replace credential file: " + Ec.message());
    }
    YTM_LOG(LogAuth, Info, "Saved {} session cookies (DPAPI-encrypted)", Jar.Size());
    return {};
}

Result<CookieJar> CredentialStore::Load() const {
    if (!Exists()) {
        return MakeError(ErrorCode::NotSignedIn, "no stored session");
    }
    std::ifstream File(FilePath, std::ios::binary);
    std::vector<char> Blob((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    if (Blob.empty() || Blob.size() > 1024 * 1024) {
        return MakeError(ErrorCode::CryptoError, "credential file is empty or implausibly large");
    }

    DATA_BLOB Input{static_cast<DWORD>(Blob.size()), reinterpret_cast<BYTE*>(Blob.data())};
    DATA_BLOB Entr = EntropyBlob();
    DATA_BLOB Output{};
    if (!CryptUnprotectData(&Input, nullptr, &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output)) {
        return MakeError(ErrorCode::CryptoError, std::format("cannot decrypt stored session ({}): signed in as a different Windows user, or the file was tampered with", GetLastError()));
    }
    std::string Plain(reinterpret_cast<const char*>(Output.pbData), Output.cbData);
    SecureZeroMemory(Output.pbData, Output.cbData);
    LocalFree(Output.pbData);

    Result<nlohmann::json> Parsed = ParseJson(Plain, JsonLimits{.MaxDepth = 4, .MaxBytes = 1024 * 1024});
    Wipe(Plain);
    if (!Parsed) {
        return MakeError(ErrorCode::CryptoError, "stored session is corrupt");
    }
    return CookieJar::FromJson(*Parsed);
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
