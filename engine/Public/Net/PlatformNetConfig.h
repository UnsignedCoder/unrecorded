#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace unsignedhx {

    /** @brief A proxy the platform reports, in curl's terms. */
    struct PlatformProxy {
        /** `host:port` for CURLOPT_PROXY (an HTTP proxy; IPv6 literals in brackets). */
        std::string Proxy;
        /** CURLOPT_NOPROXY list ("" = nothing bypasses the proxy). */
        std::string NoProxy;

        bool operator==(const PlatformProxy&) const = default;
    };

    /**
     * @brief Process-wide network settings that come from the platform rather than from the OS
     *        libraries curl reads by itself (ADR-0288).
     *
     * On Windows curl verifies with Schannel against the Windows certificate store and the proxy
     * comes from WinINet, so nothing here is set. On Android curl runs on OpenSSL, which has no
     * system store: Engine::Create fills the trust anchors from `IAndroidHost::SystemCaRoots()`
     * (only the `AndroidCAStore` `system:` aliases, never user CAs) and the proxy from
     * `IAndroidHost::DefaultProxy()`. Every HttpClient reads these per request, so one setting
     * covers InnerTube, streams, lyrics and the Jam.
     *
     * Fail-closed: on a platform that needs a bundle (HasCaBundle false on Android), OpenSSL has no
     * roots and every TLS handshake fails, rather than trusting something unintended.
     *
     * Thread-safe.
     */
    class PlatformNetConfig {
    public:
        /** @brief Replaces the trust anchors with this PEM bundle (empty: back to the library's default). */
        static void SetCaBundlePem(std::string Pem);
        /** @brief The PEM bundle, or null when none was set. Shared, so a request keeps it alive. */
        static std::shared_ptr<const std::string> GetCaBundlePem();
        /** @brief Replaces the proxy override (nullopt: back to the system proxy HttpClient read itself). */
        static void SetProxy(std::optional<PlatformProxy> Proxy);
        /** @brief The proxy override, if any. */
        static std::optional<PlatformProxy> GetProxy();

        /**
         * @brief DER certificates to one PEM bundle (`-----BEGIN CERTIFICATE-----`, base64 at 64
         *        columns). Entries that aren't plausibly a DER certificate (empty, not a SEQUENCE,
         *        over 64 KB) are skipped.
         * @param OutSkipped Set to how many entries were skipped.
         */
        static std::string DerCertificatesToPem(std::span<const std::vector<std::uint8_t>> Certificates, int& OutSkipped);

        /**
         * @brief Android's proxy exclusion list (`ProxyInfo.getExclusionList()`: host names,
         *        `*.suffix` wildcards, IP literals) as a CURLOPT_NOPROXY list. `*.x` becomes `.x`
         *        (curl matches the domain and its subdomains); entries curl can't express (other
         *        wildcards, `host:port`, empty) are dropped, so those hosts keep the proxy.
         */
        static std::string AndroidExclusionsToNoProxy(std::span<const std::string> Exclusions);

        /**
         * @brief `host:port` for CURLOPT_PROXY, or empty for an unusable host or port. IPv6
         *        literals get brackets; hosts with characters outside `[A-Za-z0-9.-:]` are refused.
         */
        static std::string FormatProxy(std::string_view Host, int Port);

        /** @brief Forgets everything (tests). */
        static void Reset();
    };

} // namespace unsignedhx
