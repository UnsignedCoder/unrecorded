#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief A paired AI client: the verified program behind the shim, and its credential's hash. */
    struct McpClientRecord {
        /** Stable id ("c-" + 16 hex), shown nowhere but logs and the activity panel's grouping. */
        std::string ClientId;
        /** What the user sees: "<image file name> (<signer or unsigned>)". */
        std::string DisplayName;
        /** Verified parent-process image path (UTF-8). The credential is bound to it. */
        std::string ImagePath;
        /** Verified signer subject, or "unsigned". */
        std::string Signer;
        /** Signer thumbprint (empty when unsigned). */
        std::string Thumbprint;
        /** SHA-256 of the credential, hex. The credential itself is only in the shim's DPAPI file. */
        std::string CredentialHash;
        /** The per-client switch (13.6). */
        bool bEnabled = true;
        /** Unix seconds. */
        std::int64_t PairedAt = 0;
        /** Unix seconds of the last connection. */
        std::int64_t LastSeen = 0;
    };

    /**
     * @brief Paired MCP clients, persisted in `<Data>/mcp/clients.json` (atomic writes), per ADR-0013
     *        and ADR-0114.
     *
     * A credential is 32 random bytes the shim stores with DPAPI; this store keeps only its SHA-256
     * and the verified image it was issued to. A credential presented by a different program is
     * rejected (and reported), so copying the file to another program isn't enough: it would also
     * have to run as the paired image. Same-user malware can still do that (documented limit).
     *
     * @note Thread-safe.
     */
    class McpPairingStore {
    public:
        /** @brief Outcome of a credential lookup. */
        enum class MatchKind : std::uint8_t {
            /** Credential known and presented by the image it was issued to. */
            Paired,
            /** No credential, or not one we issued (or it was revoked): pairing needed. */
            Unknown,
            /** A known credential presented by a different program: refused and reported. */
            WrongImage,
        };

        /** @param InFile clients.json. */
        explicit McpPairingStore(std::filesystem::path InFile);

        /** @brief Loads the file (a missing file is an empty store; a malformed one is quarantined). */
        Result<void> Load();
        /** @brief Every record. */
        std::vector<McpClientRecord> List() const;
        /**
         * @brief Looks a credential up.
         * @param Credential Hex credential from the hello (may be empty).
         * @param ImagePath Verified parent image (UTF-8).
         * @param OutRecord The record on Paired/WrongImage.
         */
        MatchKind Find(const std::string& Credential, const std::string& ImagePath, McpClientRecord& OutRecord) const;
        /**
         * @brief Pairs a client: new id and credential, saved.
         * @return The record and the credential (sent once to the shim, never stored here).
         */
        Result<std::pair<McpClientRecord, std::string>> Pair(const std::string& DisplayName, const std::string& ImagePath, const std::string& Signer,
                                                             const std::string& Thumbprint);
        /** @brief The per-client switch. */
        Result<void> SetEnabled(const std::string& ClientId, bool bEnabled);
        /** @brief Forgets one client (its credential stops working). */
        Result<void> Revoke(const std::string& ClientId);
        /** @brief Forgets every client ("Disconnect all AI"). */
        Result<void> RevokeAll();
        /**
         * @brief Moves a pairing to a new image path. Only for a signed client whose signer
         *        thumbprint and file name are unchanged (an update into a new versioned folder).
         */
        Result<void> UpdateImage(const std::string& ClientId, const std::string& ImagePath);
        /** @brief Records a connection time. */
        void Touch(const std::string& ClientId);

    private:
        /** Writes the file. Caller holds Mutex. */
        Result<void> Save() const;

        /** clients.json. */
        std::filesystem::path File;
        /** Guards Records. */
        mutable std::mutex Mutex;
        /** Records. */
        std::vector<McpClientRecord> Records;
    };
} // namespace unsignedhx
