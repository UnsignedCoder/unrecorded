#pragma once
#include <memory>
#include <string>

#include "engine/Public/Jam/JamTransport.h"

namespace unsignedhx {
    /** @brief Settings for the curl Jam transport. */
    struct CurlJamTransportOptions {
        /**
         * PEM certificates to trust instead of curl's default store (CURLOPT_CAINFO_BLOB). Empty:
         * the default store. Android hands in its system roots here (14.1.3); the conformance
         * tests hand in the CA they make for their local server. With a bundle set, revocation is
         * best effort (a private CA has no CRL to reach), which only changes anything on Schannel.
         */
        std::string CaBundlePem;
    };

    /**
     * @brief The Jam/Connect transport on libcurl (ADR-0275): REST through plain easy handles,
     *        sockets through curl's WebSocket API (`CURLOPT_CONNECT_ONLY = 2`, `curl_ws_send`,
     *        `curl_ws_recv`), and the TLS leaf certificate's SHA-256 from `CURLINFO_CERTINFO`.
     *
     * It is `CreateJamTransport()` on POSIX and Android. On Windows the engine keeps WinHTTP, and
     * this one is built only so the transport conformance tests run against both on the desktop.
     * Same rules as the WinHTTP transport: http/ws only for loopback, no cookies, redirects or
     * authentication, no Origin header, TLS 1.2 or newer, its own handles apart from HttpClient.
     */
    std::unique_ptr<IJamTransport> CreateCurlJamTransport(CurlJamTransportOptions Options = {});
} // namespace unsignedhx
