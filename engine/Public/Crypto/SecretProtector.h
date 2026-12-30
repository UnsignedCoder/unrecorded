#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Which protection a stored secret blob carries. */
    enum class SecretFormat {
        /** Not a blob we recognise (or too short). */
        Unknown,
        /** A bare DPAPI blob: the format every build before ADR-0140 wrote. */
        DpapiOnly,
        /** `UNRT` envelope: DPAPI blob sealed with AES-256-GCM under a key wrapped by a TPM key. */
        TpmWrapped,
        /** `UNRA` envelope sealed by an Android Keystore key (KeystoreEnvelope.h, ADR-0287). */
        KeystoreWrapped,
    };

    /** @brief How a SecretProtector protects new secrets. */
    struct SecretProtectorOptions {
        /** Wrap with the TPM when one is usable; false writes DPAPI-only blobs (and still reads both). */
        bool bUseTpm = true;
        /** Name of the user-scoped TPM key (ASCII letters, digits, `-`, `.`, `_`); empty means SecretProtector::DefaultKeyName(). */
        std::string KeyName;
    };

    /**
     * @brief Protects small secrets at rest (the session cookies, the audio cache key) with DPAPI
     *        and, when the machine has a TPM, a non-exportable TPM key (M0-09, ADR-0140).
     *
     * Envelope (`TpmWrapped`), little-endian:
     * `"UNRT" | u8 version=1 | u8 oaep (1=SHA-256, 2=SHA-1) | u16 nameBytes | key name (UTF-16) |
     *  u16 wrappedBytes | RSA-OAEP(TPM key, K) | 12-byte nonce | AES-256-GCM_K(DPAPI(plain))`,
     * with everything before the nonce as the GCM AAD. K is a fresh random 256-bit key per blob.
     * The TPM key is an RSA-2048 decrypt-only key in the Microsoft Platform Crypto Provider, scoped
     * to the current user (no admin rights needed), so its private half never leaves the TPM.
     *
     * What this adds over DPAPI alone:
     * - the blob is useless off this machine, even with the user's password or DPAPI master keys
     *   (the offline "grab the files + master keys, decrypt at home" infostealer workflow);
     * - every decryption is a TPM operation on this PC, so bulk harvesting has to happen live.
     *
     * What it does NOT stop: code running as this user on this machine, which can ask the TPM to
     * unwrap exactly like we do. It is a mitigation, not a fix (docs/SECURITY.md, M0-09).
     *
     * Without a usable TPM (none, disabled, a VM without vTPM) new blobs are DPAPI-only, exactly as
     * before. Reading accepts both formats; callers re-protect a DpapiOnly blob to migrate it.
     *
     * On Android (`Private/Platform/Posix/SecretProtector.cpp`) there is no DPAPI or TPM: secrets
     * are `UNRA` envelopes sealed by the Keystore through the process's IAndroidHost
     * (KeystoreEnvelope, ADR-0287). The entropy string becomes the envelope's purpose (in the
     * AAD), the key alias is `KeyName` or `unrecorded.secrets.v1`, and a missing or invalidated
     * key makes Unprotect return ErrorCode::KeyLost. Without a host every call fails closed.
     *
     * @note Thread-safe: immutable after construction; every call opens its own CNG handles.
     * @see docs/engine/AUTH.md, docs/engine/CACHE_AND_ENCRYPTION.md
     */
    class SecretProtector {
    public:
        /** @brief Result of Unprotect: the plaintext and the format it was stored in. */
        struct Unprotected {
            /** The secret. Callers wipe it (SecureMemory::Zero) when done. */
            std::vector<std::uint8_t> Plain;
            /** The stored format; DpapiOnly means the caller should migrate the blob. */
            SecretFormat Format = SecretFormat::Unknown;
        };

        /**
         * @param InEntropy DPAPI optional entropy (an app constant: a speed bump against blind callers, not a secret).
         * @param InOptions TPM use and key name.
         */
        explicit SecretProtector(std::string_view InEntropy, SecretProtectorOptions InOptions = {});

        /**
         * @brief Protects Plain: TPM envelope when a TPM is usable and allowed, else DPAPI-only.
         * @param Plain Secret bytes (at most 1 MiB).
         * @param Description DPAPI description stored in the blob (UTF-8, not secret).
         */
        Result<std::vector<std::uint8_t>> Protect(std::span<const std::uint8_t> Plain, std::string_view Description) const;

        /**
         * @brief Recovers a secret in either format.
         * @param Blob Stored bytes.
         * @return CryptoError for a tampered blob, the wrong user or a TPM key that no longer
         *         exists (permanent); DeviceError when the TPM is present but failed this time
         *         (transient: callers must not discard data on it).
         */
        Result<Unprotected> Unprotect(std::span<const std::uint8_t> Blob) const;

        /** @brief True if this protector would write TpmWrapped blobs (TPM allowed and its key opens or can be created). */
        bool WillUseTpm() const;

        /** @brief Recognises a stored blob's format from its header without decrypting it. */
        static SecretFormat DetectFormat(std::span<const std::uint8_t> Blob);

        /**
         * @brief `Unrecorded-SecretWrap-v1`, plus a hash of YTM_DESKTOP_HOME when that override is
         *        set, so test and CLI homes never share (or delete) the real profile's key.
         */
        static std::string DefaultKeyName();

        /**
         * @brief Deletes a user-scoped TPM key (tests, and a future "reset secure storage").
         * @param Name Key name; succeeds if it doesn't exist.
         */
        static Result<void> DeleteTpmKey(const std::string& Name);

    private:
        /** DPAPI entropy bytes. */
        std::string Entropy;
        /** TPM use and key name (KeyName already defaulted). */
        SecretProtectorOptions Options;
    };
} // namespace unsignedhx
