#include "engine/Public/Connect/ConnectGroupStore.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <vector>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Crypto/SecretProtector.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Jam/JamIdentity.h"

namespace unsignedhx {

namespace {
    /** DPAPI only (like jam-key.bin): the group secret is worth less than the YouTube cookies. */
    SecretProtector Protector() { return SecretProtector("unrecorded-connect-group-v1", SecretProtectorOptions{.bUseTpm = false, .KeyName = {}}); }
} // namespace

void ConnectGroupRecord::Wipe() { SecureMemory::Zero(Secret.data(), Secret.size()); }

namespace ConnectGroupStore {

std::filesystem::path DefaultFile() { return Paths::GetNoBackupDir() / "connect-group.bin"; }

Result<std::optional<ConnectGroupRecord>> Load(const std::filesystem::path& File) {
    std::error_code Ec;
    if (!std::filesystem::exists(File, Ec)) {
        return std::optional<ConnectGroupRecord>{};
    }
    std::ifstream In(File, std::ios::binary);
    const std::vector<std::uint8_t> Blob((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    if (Blob.empty() || Blob.size() > 64 * 1024) {
        return MakeError(ErrorCode::CryptoError, "Connect group file is empty or implausibly large");
    }
    Result<SecretProtector::Unprotected> Plain = Protector().Unprotect(Blob);
    if (!Plain && Plain.error().Code == ErrorCode::KeyLost) {
        // The platform key is gone for good (ADR-0287): no group, as after leaving it. The phone
        // pairs again; the file would never open, so it goes.
        std::filesystem::remove(File, Ec);
        return std::optional<ConnectGroupRecord>{};
    }
    if (!Plain) {
        return std::unexpected(Plain.error());
    }
    const std::string Text(Plain->Plain.begin(), Plain->Plain.end());
    SecureMemory::Zero(Plain->Plain.data(), Plain->Plain.size());
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 4, .MaxBytes = 8192});
    std::string Scratch = Text;
    SecureMemory::Zero(Scratch.data(), Scratch.size());
    if (!Doc || !Doc->is_object() || Doc->value("v", 0) != 1 || !(*Doc)["secret"].is_string() || !(*Doc)["server"].is_string()) {
        return MakeError(ErrorCode::CryptoError, "Connect group file has an unknown format");
    }
    Result<std::vector<std::uint8_t>> Secret = Base64UrlDecode((*Doc)["secret"].get<std::string>());
    if (!Secret || Secret->size() != 32) {
        return MakeError(ErrorCode::CryptoError, "Connect group file holds no valid secret");
    }
    ConnectGroupRecord Out;
    std::copy_n(Secret->begin(), 32, Out.Secret.begin());
    SecureMemory::Zero(Secret->data(), Secret->size());
    Out.ServerUrl = (*Doc)["server"].get<std::string>();
    return std::optional<ConnectGroupRecord>(std::move(Out));
}

Result<void> Save(const std::filesystem::path& File, const ConnectGroupRecord& Record) {
    std::string Text = nlohmann::json{{"v", 1}, {"secret", Base64UrlEncode(Record.Secret)}, {"server", Record.ServerUrl}}.dump();
    Result<std::vector<std::uint8_t>> Blob =
        Protector().Protect(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()), "Unrecorded Connect group");
    SecureMemory::Zero(Text.data(), Text.size());
    if (!Blob) {
        return std::unexpected(Blob.error());
    }
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    return WriteFileAtomic(File, *Blob);
}

Result<void> Remove(const std::filesystem::path& File) {
    std::error_code Ec;
    std::filesystem::remove(File, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "couldn't delete the Connect group file");
    }
    return {};
}

} // namespace ConnectGroupStore
} // namespace unsignedhx
