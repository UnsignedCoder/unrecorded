#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "engine/Public/Api/IAndroidHost.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /**
     * @brief The `UNRA` envelope: a secret sealed by a platform keystore key through IAndroidHost
     *        (SecretProtector's Android half, PLATFORM_ANDROID.md "Storage and secrets", ADR-0287).
     *
     * Layout, version 1:
     * `"UNRA" | u8 version=1 | u8 key level (HostKeyLevel) | 12-byte IV | AES-256-GCM ciphertext | 16-byte tag`.
     *
     * The AAD is `"UNRA" | version | purpose`, where the purpose is the SecretProtector's entropy
     * string (cookies, cache key, Jam key, Connect group): a blob made for one purpose doesn't
     * open as another. The key level is not in the AAD because the Keystore only reports it after
     * sealing (a StrongBox request can fall back to the TEE); it is diagnostic only, and
     * tampering with it changes nothing but the diagnostic bundle's wording.
     *
     * The IV comes from the Keystore (`setRandomizedEncryptionRequired(true)`): we never choose one.
     *
     * Portable: no JNI here. The host is the JNI `AndroidHost` on Android and FakeAndroidHost in tests.
     */
    namespace KeystoreEnvelope {
        /** @brief The one Keystore key alias for secrets (`unrecorded.secrets.v1`); purposes are separated by the AAD. */
        inline constexpr std::string_view DefaultKeyAlias = "unrecorded.secrets.v1";
        /** @brief The envelope version this build writes and reads. */
        inline constexpr std::uint8_t Version = 1;
        /** @brief Magic + version + level. */
        inline constexpr std::size_t HeaderBytes = 6;
        /** @brief GCM IV length the Keystore uses. */
        inline constexpr std::size_t IvBytes = 12;
        /** @brief GCM tag length. */
        inline constexpr std::size_t TagBytes = 16;
        /** @brief Largest secret we seal (the session cookies are a few KB). */
        inline constexpr std::size_t MaxPlainBytes = 1024 * 1024;

        /** @brief What Open returns. */
        struct Opened {
            /** The secret; callers wipe it (SecureMemory::Zero). */
            std::vector<std::uint8_t> Plain;
            /** Where the key lives, as recorded when sealed (diagnostic only). */
            HostKeyLevel Level = HostKeyLevel::Software;
        };

        /** @brief True when Blob starts with the `UNRA` magic and a version this build reads. */
        bool LooksLike(std::span<const std::uint8_t> Blob);

        /**
         * @brief Seals Plain with the host key KeyAlias for Purpose.
         * @return The envelope; InvalidArgument for an empty alias or purpose or an oversized
         *         secret; CryptoError when the host returns a malformed seal; the host's error otherwise.
         */
        Result<std::vector<std::uint8_t>> Seal(IAndroidHost& Host, std::string_view KeyAlias, std::string_view Purpose, std::span<const std::uint8_t> Plain);

        /**
         * @brief Opens an envelope made by Seal for the same alias and purpose.
         * @return KeyLost when the host reports the key missing or invalidated (permanent: the
         *         caller deletes the blob); CryptoError for a malformed, tampered or wrong-purpose
         *         blob; any other host error unchanged (DeviceError is transient: keep the blob).
         */
        Result<Opened> Open(IAndroidHost& Host, std::string_view KeyAlias, std::string_view Purpose, std::span<const std::uint8_t> Blob);

        /**
         * @brief The host SecretProtector uses on this platform. Engine::Create sets it from its
         *        IAndroidHost before anything loads a secret; null on the desktop. Thread-safe.
         */
        void SetProcessHost(std::shared_ptr<IAndroidHost> Host);
        /** @brief The host set by SetProcessHost, or null. Thread-safe. */
        std::shared_ptr<IAndroidHost> GetProcessHost();
    } // namespace KeystoreEnvelope

} // namespace unsignedhx
