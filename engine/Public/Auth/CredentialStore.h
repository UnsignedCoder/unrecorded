#pragma once
#include <filesystem>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Crypto/SecretProtector.h"

namespace unsignedhx {
    /**
     * @brief Persists the CookieJar encrypted at rest with DPAPI (user-bound) and, when the
     *        machine has a TPM, a TPM-wrapped key (machine-bound; SecretProtector, ADR-0140).
     *
     * File: `<Data>/cookies.bin`: a SecretProtector blob of the jar's JSON. DPAPI uses
     * app-specific entropy, so another app calling CryptUnprotectData blindly gets nothing
     * useful without also knowing the entropy constant (a speed bump, not a secret: the
     * source is public). A DPAPI-only file from an older build is re-protected with the TPM
     * on its first successful Load (migration).
     *
     * What this protects against: other Windows users, offline disk theft and backups, and
     * (with a TPM) the stolen file plus the user's DPAPI master keys or password used on
     * another machine. What it does NOT: malware running as this user on this PC (it can
     * call DPAPI and the TPM too). See the threat model in docs/SECURITY.md (M0-09).
     *
     * @note Plaintext buffers are wiped with SecureMemory::Zero after use.
     * @see docs/engine/AUTH.md
     */
    class CredentialStore {
    public:
        /**
         * @param InFilePath Usually Paths::GetDataDir() / "cookies.bin".
         * @param InProtection TPM use and key name (defaults: TPM when available, DefaultKeyName()).
         */
        explicit CredentialStore(std::filesystem::path InFilePath, SecretProtectorOptions InProtection = {});

        /** @brief Encrypts and writes the jar atomically (temp file + rename). */
        Result<void> Save(const CookieJar& Jar) const;

        /**
         * @brief Reads and decrypts the jar.
         * @return NotSignedIn if no file exists; CryptoError if it can't be decrypted
         *         (other user, other machine, TPM cleared, tampered); DeviceError if the TPM
         *         failed transiently (the file is kept).
         */
        Result<CookieJar> Load() const;

        /** @brief Deletes the stored credentials (sign out). Succeeds if already absent. */
        Result<void> Clear() const;

        /** @brief True if a credential file exists (doesn't validate it). */
        bool Exists() const;

    private:
        /** Location of the encrypted blob. */
        std::filesystem::path FilePath;
        /** DPAPI + TPM protection of the blob. */
        SecretProtector Protector;
    };
} // namespace unsignedhx
