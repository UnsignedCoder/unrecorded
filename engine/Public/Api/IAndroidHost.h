#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /** @brief Where an Android Keystore key lives (recorded in the `UNRA` envelope, PLATFORM_ANDROID.md). */
    enum class HostKeyLevel : std::uint8_t {
        /** Software-backed key (emulators, old devices). */
        Software = 0,
        /** Trusted Execution Environment. */
        Tee = 1,
        /** StrongBox secure element (`FEATURE_STRONGBOX_KEYSTORE`). */
        StrongBox = 2,
    };

    /** @brief What Seal returns: the engine wraps it in its `UNRA` envelope. */
    struct HostSealed {
        /** The key's level, recorded so the diagnostic bundle can say where secrets live. */
        HostKeyLevel Level = HostKeyLevel::Software;
        /** The 12-byte GCM IV the Keystore chose (`setRandomizedEncryptionRequired(true)`). */
        std::vector<std::uint8_t> Iv;
        /** Ciphertext with the 16-byte GCM tag appended. */
        std::vector<std::uint8_t> CiphertextWithTag;
    };

    /** @brief The default network as `ConnectivityManager` reports it (ADR-0257, ADR-0263). */
    struct HostNetworkState {
        /** A default network with `NET_CAPABILITY_INTERNET` exists. */
        bool bOnline = true;
        /** `NET_CAPABILITY_VALIDATED`: the system's own probe reached the internet. */
        bool bValidated = true;
        /** `NET_CAPABILITY_NOT_METERED`. */
        bool bUnmetered = true;
        /** Data Saver is on for this app (`getRestrictBackgroundStatus() == ENABLED`). */
        bool bDataSaver = false;

        bool operator==(const HostNetworkState&) const = default;
    };

    /** @brief The proxy `ConnectivityManager.getDefaultProxy()` reports. PAC URLs are never evaluated (ADR-0257). */
    struct HostProxy {
        /** Proxy host name or address (UTF-8). Empty when only a PAC URL is set. */
        std::string Host;
        /** Proxy port (1..65535). */
        int Port = 0;
        /** Hosts that bypass the proxy, as Android lists them. */
        std::vector<std::string> Exclusions;
        /** A PAC URL is configured: the engine goes direct and logs it. */
        bool bPacOnly = false;
    };

    /** @brief Why the previous process ended (`ApplicationExitInfo`, API 30+), for the diagnostic bundle. */
    struct HostExitReason {
        enum class Kind : std::uint8_t { Other, Crash, NativeCrash, Anr, LowMemory, UserRequested, Signaled, ExitSelf };
        Kind Reason = Kind::Other;
        /** When it ended, Unix milliseconds. */
        std::int64_t TimestampMs = 0;
        /** Exit status or signal number. */
        int Status = 0;
        /** The system's short description (never holds user data; still redacted by BundleRedactor). */
        std::string Description;
    };

    /**
     * @brief The Android services the portable engine needs, implemented by the app's JNI layer
     *        (`AndroidHost`, 14.2.2) and passed to `Engine::Create` (ADR-0251).
     *
     * Portable engine code never calls JNI; everything Java-only goes through here. The desktop
     * passes no host. Tests pass `FakeAndroidHost` (tests/engine/Api/FakeAndroidHost.h).
     *
     * Threading: every method may be called from any engine thread (TaskPool workers included);
     * the implementation attaches that thread to the JVM itself. Methods may block for I/O (the
     * Keystore) but never call back into the engine synchronously.
     *
     * Secrets: Seal/Open see plaintext; an implementation must never log arguments or results.
     */
    class IAndroidHost {
    public:
        using NetworkListener = std::function<void(const HostNetworkState&)>;

        virtual ~IAndroidHost() = default;

        // --- Keystore (14.1.2, SecretProtector's Android half) ---

        /**
         * @brief AES-256-GCM encrypts with the non-exportable Keystore key `KeyAlias`, creating
         *        it on first use (StrongBox when present).
         * @param Aad Additional authenticated data (the engine passes its envelope header plus the purpose).
         */
        virtual Result<HostSealed> Seal(std::string_view KeyAlias, std::span<const std::uint8_t> Plaintext, std::span<const std::uint8_t> Aad) = 0;
        /**
         * @brief Decrypts what Seal produced. A missing or invalidated key returns
         *        ErrorCode::NotFound (the engine then treats the blob as lost); a tag mismatch
         *        returns ErrorCode::CryptoError.
         */
        virtual Result<std::vector<std::uint8_t>> Open(std::string_view KeyAlias, std::span<const std::uint8_t> Iv, std::span<const std::uint8_t> CiphertextWithTag,
                                                       std::span<const std::uint8_t> Aad) = 0;
        /** @brief Deletes the key (sign-out wipes, a lost-key reset). Deleting a missing key succeeds. */
        virtual Result<void> DeleteKey(std::string_view KeyAlias) = 0;

        // --- Network (ADR-0257, ADR-0263) ---

        /** @brief The default network right now. */
        virtual HostNetworkState CurrentNetwork() = 0;
        /**
         * @brief Sets the one listener for default-network changes (`registerDefaultNetworkCallback`,
         *        Data Saver broadcasts); an empty function removes it. Called on a host thread.
         *        Returns only once no call to the previous listener is still running, so the
         *        engine can clear it in its destructor and then free what it captured.
         */
        virtual void SetNetworkListener(NetworkListener Listener) = 0;
        /** @brief The default proxy, or nothing for a direct connection. */
        virtual std::optional<HostProxy> DefaultProxy() = 0;

        // --- TLS trust (14.1.3) ---

        /** @brief DER certificates of the `AndroidCAStore` aliases with the `system:` prefix. User CAs are never included. */
        virtual Result<std::vector<std::vector<std::uint8_t>>> SystemCaRoots() = 0;

        // --- JS sandbox (ADR-0255) ---

        /**
         * @brief Binds the isolated `JsBoxService` instance `Instance` and hands it `SocketFd`
         *        (the child end of a socketpair) through `IJsBox.attach`. The host owns the fd
         *        from the call on, success or not.
         */
        virtual Result<void> AttachJsBox(std::string_view Instance, int SocketFd) = 0;
        /** @brief Unbinds that instance (idle timeout, a deadline overrun); the process goes away. */
        virtual void DetachJsBox(std::string_view Instance) = 0;

        // --- Diagnostics ---

        /** @brief Recent exit reasons of this app's earlier processes, newest first. */
        virtual std::vector<HostExitReason> RecentExitReasons() = 0;
    };

} // namespace unsignedhx
