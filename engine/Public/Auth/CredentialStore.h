#pragma once
#include <filesystem>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Persists the CookieJar encrypted at rest with Windows DPAPI (user-bound).
     *
     * File: `<Data>/cookies.bin`, which is a DPAPI blob of the jar's JSON, with
     * app-specific entropy, so another app calling CryptUnprotectData blindly gets nothing
     * useful without also knowing the entropy constant (a speed bump, not a secret: the
     * source is public).
     *
     * What this protects against: other Windows users, offline disk theft and backups.
     * What it does NOT: malware running as this user (it can call DPAPI too). See the
     * threat model in docs/SECURITY.md.
     *
     * @note Plaintext buffers are wiped with SecureZeroMemory after use.
     * @see docs/engine/AUTH.md
     */
    class CredentialStore {
    public:
        /** @param InFilePath Usually Paths::GetDataDir() / "cookies.bin". */
        explicit CredentialStore(std::filesystem::path InFilePath);

        /** @brief Encrypts and writes the jar atomically (temp file + rename). */
        Result<void> Save(const CookieJar& Jar) const;

        /**
         * @brief Reads and decrypts the jar.
         * @return NotSignedIn if no file exists; CryptoError if it can't be decrypted
         *         (other user, other machine, tampered).
         */
        Result<CookieJar> Load() const;

        /** @brief Deletes the stored credentials (sign out). Succeeds if already absent. */
        Result<void> Clear() const;

        /** @brief True if a credential file exists (doesn't validate it). */
        bool Exists() const;

    private:
        /** Location of the encrypted blob. */
        std::filesystem::path FilePath;
    };
} // namespace unsignedhx
