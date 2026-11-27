#include "engine/Public/Mcp/McpPairingStore.h"

#include <chrono>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Mcp/ShimProtocol.h"

namespace unsignedhx {

namespace {
    std::int64_t NowUtc() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

    /** Constant-time comparison of two equal-length strings. */
    bool SameSecret(const std::string& A, const std::string& B) {
        if (A.size() != B.size()) {
            return false;
        }
        unsigned char Diff = 0;
        for (std::size_t I = 0; I < A.size(); ++I) {
            Diff |= static_cast<unsigned char>(A[I] ^ B[I]);
        }
        return Diff == 0;
    }

    bool SameImage(const std::string& A, const std::string& B) {
        if (A.size() != B.size()) {
            return false;
        }
        for (std::size_t I = 0; I < A.size(); ++I) {
            const auto Lower = [](char C) { return (C >= 'A' && C <= 'Z') ? static_cast<char>(C - 'A' + 'a') : C; };
            if (Lower(A[I]) != Lower(B[I])) {
                return false;
            }
        }
        return true;
    }
} // namespace

McpPairingStore::McpPairingStore(std::filesystem::path InFile) : File(std::move(InFile)) {}

Result<void> McpPairingStore::Load() {
    std::scoped_lock Lock(Mutex);
    Records.clear();
    std::ifstream In(File, std::ios::binary);
    if (!In) {
        return {}; // nothing paired yet
    }
    std::stringstream Buffer;
    Buffer << In.rdbuf();
    In.close();
    Result<nlohmann::json> Doc = ParseJson(Buffer.str(), JsonLimits{16, 1024 * 1024});
    const auto Quarantine = [&] {
        // Link-safe rename by handle (ADR-0141).
        (void)SafeFs::Rename(File, std::filesystem::path(File) += ".corrupt", true);
        YTM_LOG(LogMcp, Error, "MCP pairing file was malformed; moved aside (every client must pair again)");
    };
    if (!Doc || !Doc->is_object() || !(*Doc)["clients"].is_array()) {
        Quarantine();
        return {};
    }
    for (const nlohmann::json& C : (*Doc)["clients"]) {
        if (!C.is_object() || !C.value("id", nlohmann::json()).is_string() || !C.value("credential_sha256", nlohmann::json()).is_string() ||
            !C.value("image", nlohmann::json()).is_string()) {
            Quarantine();
            Records.clear();
            return {};
        }
        McpClientRecord R;
        R.ClientId = C["id"].get<std::string>();
        R.CredentialHash = C["credential_sha256"].get<std::string>();
        R.ImagePath = C["image"].get<std::string>();
        R.DisplayName = C.value("display", std::string{});
        R.Signer = C.value("signer", std::string{});
        R.Thumbprint = C.value("thumbprint", std::string{});
        R.bEnabled = C.value("enabled", true);
        R.PairedAt = C.value("paired_at", std::int64_t{0});
        R.LastSeen = C.value("last_seen", std::int64_t{0});
        Records.push_back(std::move(R));
    }
    return {};
}

Result<void> McpPairingStore::Save() const {
    nlohmann::json Clients = nlohmann::json::array();
    for (const McpClientRecord& R : Records) {
        Clients.push_back({{"id", R.ClientId}, {"display", R.DisplayName}, {"image", R.ImagePath}, {"signer", R.Signer}, {"thumbprint", R.Thumbprint},
                           {"credential_sha256", R.CredentialHash}, {"enabled", R.bEnabled}, {"paired_at", R.PairedAt}, {"last_seen", R.LastSeen}});
    }
    const std::string Text = nlohmann::json({{"format", "unrecorded-mcp-clients-v1"}, {"clients", Clients}}).dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    return WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

std::vector<McpClientRecord> McpPairingStore::List() const {
    std::scoped_lock Lock(Mutex);
    return Records;
}

McpPairingStore::MatchKind McpPairingStore::Find(const std::string& Credential, const std::string& ImagePath, McpClientRecord& OutRecord) const {
    if (!ShimProtocol::IsCredential(Credential)) {
        return MatchKind::Unknown;
    }
    const std::string Digest = Hash::ToHex(Hash::Sha256(Credential));
    std::scoped_lock Lock(Mutex);
    for (const McpClientRecord& R : Records) {
        if (SameSecret(R.CredentialHash, Digest)) {
            OutRecord = R;
            return SameImage(R.ImagePath, ImagePath) ? MatchKind::Paired : MatchKind::WrongImage;
        }
    }
    return MatchKind::Unknown;
}

Result<std::pair<McpClientRecord, std::string>> McpPairingStore::Pair(const std::string& DisplayName, const std::string& ImagePath, const std::string& Signer,
                                                                      const std::string& Thumbprint) {
    Result<std::vector<std::uint8_t>> Secret = AesGcm::RandomBytes(32);
    Result<std::vector<std::uint8_t>> IdBytes = AesGcm::RandomBytes(8);
    if (!Secret || !IdBytes) {
        return MakeError(ErrorCode::CryptoError, "no randomness for a pairing credential");
    }
    const std::string Credential = Hash::ToHex(*Secret);
    McpClientRecord R;
    R.ClientId = "c-" + Hash::ToHex(*IdBytes);
    R.DisplayName = DisplayName;
    R.ImagePath = ImagePath;
    R.Signer = Signer;
    R.Thumbprint = Thumbprint;
    R.CredentialHash = Hash::ToHex(Hash::Sha256(Credential));
    R.PairedAt = NowUtc();
    R.LastSeen = R.PairedAt;
    std::scoped_lock Lock(Mutex);
    // One record per program: pairing it again replaces the old credential.
    std::erase_if(Records, [&](const McpClientRecord& Old) { return SameImage(Old.ImagePath, ImagePath); });
    Records.push_back(R);
    if (Result<void> Saved = Save(); !Saved) {
        return std::unexpected(Saved.error());
    }
    return std::pair{R, Credential};
}

Result<void> McpPairingStore::SetEnabled(const std::string& ClientId, const bool bEnabled) {
    std::scoped_lock Lock(Mutex);
    for (McpClientRecord& R : Records) {
        if (R.ClientId == ClientId) {
            R.bEnabled = bEnabled;
            return Save();
        }
    }
    return MakeError(ErrorCode::NotFound, "unknown client");
}

Result<void> McpPairingStore::Revoke(const std::string& ClientId) {
    std::scoped_lock Lock(Mutex);
    std::erase_if(Records, [&](const McpClientRecord& R) { return R.ClientId == ClientId; });
    return Save();
}

Result<void> McpPairingStore::RevokeAll() {
    std::scoped_lock Lock(Mutex);
    Records.clear();
    return Save();
}

Result<void> McpPairingStore::UpdateImage(const std::string& ClientId, const std::string& ImagePath) {
    std::scoped_lock Lock(Mutex);
    for (McpClientRecord& R : Records) {
        if (R.ClientId == ClientId) {
            R.ImagePath = ImagePath;
            return Save();
        }
    }
    return MakeError(ErrorCode::NotFound, "unknown client");
}

void McpPairingStore::Touch(const std::string& ClientId) {
    std::scoped_lock Lock(Mutex);
    for (McpClientRecord& R : Records) {
        if (R.ClientId == ClientId) {
            R.LastSeen = NowUtc();
            (void)Save();
        }
    }
}

} // namespace unsignedhx
