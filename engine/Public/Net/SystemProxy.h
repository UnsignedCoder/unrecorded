#pragma once

#include <optional>
#include <string>

#include "engine/Public/Api/IAndroidHost.h"

namespace unsignedhx {

    /**
     * @brief The proxy every HttpClient transfer goes through (ADR-0238, ADR-0251 seam).
     *
     * Windows reads the user's WinINet setting (Private/Platform/Win/SystemProxy.cpp). Android has
     * no system call for it in native code: the engine hands it the host's
     * `ConnectivityManager.getDefaultProxy()` (IAndroidHost::DefaultProxy) at start and after every
     * network change (Private/Platform/Posix/SystemProxy.cpp). PAC scripts are never evaluated.
     */
    namespace SystemProxy {

        /** @brief A proxy in curl's terms. */
        struct Setting {
            /** CURLOPT_PROXY ("host:port", "[v6]:port"); empty = direct. */
            std::string Proxy;
            /** CURLOPT_NOPROXY list ("" = nothing skips the proxy). */
            std::string NoProxy;

            bool operator==(const Setting&) const = default;
        };

        /**
         * @brief The proxy for the next transfer.
         *
         * Windows: the WinINet setting, read once per process. Elsewhere: the host proxy last given
         * to SetHost (direct until then).
         */
        Setting Current();

        /**
         * @brief Sets the host's proxy (Android), or clears it with nullopt. Thread-safe; logs a
         *        change once.
         */
        void SetHost(const std::optional<HostProxy>& Proxy);

        /**
         * @brief Converts the host's proxy to curl's terms. A PAC-only setting, an empty host, a
         *        port outside 1..65535 or a host with characters a host name can't have give
         *        direct (empty Proxy).
         * @note Public for tests.
         */
        Setting FromHost(const HostProxy& Proxy);

        namespace Detail {
            /** The proxy last given to SetHost, converted (empty when none). */
            Setting HostSetting();
        } // namespace Detail
    } // namespace SystemProxy
} // namespace unsignedhx
