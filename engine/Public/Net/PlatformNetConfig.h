#pragma once
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace unsignedhx {

    /**
     * @brief The TLS trust anchors that come from the platform rather than from the OS libraries
     *        curl reads by itself (ADR-0288).
     *
     * On Windows curl verifies with Schannel against the Windows certificate store, so nothing here
     * is set. On Android curl runs on OpenSSL, which has no system store: Engine::Create fills the
     * trust anchors from `IAndroidHost::SystemCaRoots()` (only the `AndroidCAStore` `system:`
     * aliases, never user CAs). Every HttpClient reads them per request, so one setting covers
     * InnerTube, streams, lyrics and the Jam. The proxy is SystemProxy.h's.
     *
     * Fail-closed: on a platform that needs a bundle (Android), OpenSSL has no roots and every TLS
     * handshake fails, rather than trusting something unintended.
     *
     * Thread-safe.
     */
    class PlatformNetConfig {
    public:
        /** @brief Replaces the trust anchors with this PEM bundle (empty: back to the library's default). */
        static void SetCaBundlePem(std::string Pem);
        /** @brief The PEM bundle, or null when none was set. Shared, so a request keeps it alive. */
        static std::shared_ptr<const std::string> GetCaBundlePem();

        /**
         * @brief DER certificates to one PEM bundle (`-----BEGIN CERTIFICATE-----`, base64 at 64
         *        columns). Entries that aren't plausibly a DER certificate (empty, not a SEQUENCE,
         *        over 64 KB) are skipped.
         * @param OutSkipped Set to how many entries were skipped.
         */
        static std::string DerCertificatesToPem(std::span<const std::vector<std::uint8_t>> Certificates, int& OutSkipped);

        /** @brief Forgets everything (tests). */
        static void Reset();
    };

} // namespace unsignedhx
