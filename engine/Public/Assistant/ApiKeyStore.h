#pragma once
#include <filesystem>
#include <mutex>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The assistant's provider API keys, DPAPI-protected at rest (plan 13.7, AI_AND_MCP §3 "Keys").
     *
     * One file per provider id (`<DataDir>/assistant/<provider>.key`), each a CryptProtectData blob
     * (current user, app-specific entropy, no UI). The key is decrypted only inside the engine,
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
     * @note Thread-safe (one mutex). Windows implementation in Private/Platform/Win.
     */
    class ApiKeyStore {
    public:
        /** @param InDirectory Folder that holds the key files. */
        explicit ApiKeyStore(std::filesystem::path InDirectory);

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
        /** Serialises file access. */
        mutable std::mutex Mutex;
    };
} // namespace unsignedhx
