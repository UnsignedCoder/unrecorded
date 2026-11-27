#pragma once
#include <filesystem>
#include <mutex>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/SecretProtector.h"

namespace unsignedhx {
    /**
     * @brief The assistant's provider API keys, protected at rest (plan 13.7, AI_AND_MCP §3 "Keys").
     *
     * One file per provider id (`<DataDir>/assistant/<provider>.key`), each a SecretProtector blob:
     * DPAPI (current user, app-specific entropy) sealed under a non-exportable TPM key when the
     * machine has one, the same protection as `cookies.bin` (ADR-0140). Older DPAPI-only files are
     * re-wrapped on first read. Files are replaced through SafeFs-backed WriteFileAtomic (ADR-0141).
     * The key is decrypted only inside the engine,
     * right before a request, into a buffer the caller wipes (WipeSecret). Rules:
     * - **never handed to QML/UI**: the UI calls Save() with what the user typed and afterwards
     *   only ever learns HasKey() (no getter is reachable through the Engine API)
     * - never logged: Logger::Redact masks `sk-`, `sk-ant-`, `Bearer` and `x-api-key` values
     *   (tests in LoggerTests), and nothing here formats a key into a message
     * - excluded from diagnostic bundles (they never collect `assistant/`) and crash reports
     *   (text-only, no memory)
     *
     * Provider ids are app-defined (`^[a-z0-9_]{1,32}$`), so no path can be built from user text.
     *
     * @note Thread-safe (one mutex).
     */
    class ApiKeyStore {
    public:
        /**
         * @param InDirectory Folder that holds the key files.
         * @param InProtection TPM use (tests can turn it off; the default key name follows YTM_DESKTOP_HOME).
         */
        explicit ApiKeyStore(std::filesystem::path InDirectory, SecretProtectorOptions InProtection = {});

        /**
         * @brief Stores (replaces) a provider's key.
         * @param ProviderId App-defined id.
         * @param Key The key (trimmed; 1..512 printable ASCII characters).
         */
        Result<void> Save(const std::string& ProviderId, const std::string& Key);
        /** @brief Decrypts a provider's key. NotFound when none is stored. Wipe the result after use. */
        Result<std::string> Load(const std::string& ProviderId) const;
        /** @brief True if a key file exists for the provider. */
        bool HasKey(const std::string& ProviderId) const;
        /** @brief Deletes a provider's key file. */
        Result<void> Remove(const std::string& ProviderId);

        /** @brief Overwrites and clears a string that held a secret. */
        static void WipeSecret(std::string& Secret);
        /** @brief `^[a-z0-9_]{1,32}$`. */
        static bool IsValidProviderId(const std::string& ProviderId);

    private:
        /** Key file of a provider. */
        std::filesystem::path FileFor(const std::string& ProviderId) const;

        /** Folder of the key files. */
        std::filesystem::path Directory;
        /** Seals and opens the key blobs. */
        SecretProtector Protector;
        /** Serialises file access. */
        mutable std::mutex Mutex;
    };
} // namespace unsignedhx
