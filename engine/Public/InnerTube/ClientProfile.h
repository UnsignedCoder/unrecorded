#pragma once
#include <string>

#include <nlohmann/json.hpp>

namespace unsignedhx {
    /**
     * @brief An InnerTube client identity other than the default WEB_REMIX one.
     *
     * The stream resolver's client-strategy chain (plan 3.1.1, ADR-0017) asks `/player` as a
     * different client when the default one can't give a fully fetchable stream, e.g. signed
     * out, where WEB_REMIX URLs need a GVS PoToken and 403 past the first ~1 MB on most tracks.
     *
     * @note Values follow what the real apps send; when YouTube retires a version, update it
     *       here and in docs/engine/STREAM_RESOLVER.md (breakage playbook).
     * @see InnerTubeClient::PostAs, StreamResolver
     */
    struct ClientProfile {
        /** `context.client.clientName`. */
        std::string ClientName;
        /** `context.client.clientVersion`. */
        std::string ClientVersion;
        /** Numeric id for the X-Youtube-Client-Name header. */
        int ClientNameId = 0;
        /** User-Agent header and `context.client.userAgent`. */
        std::string UserAgent;
        /** API host (`www.youtube.com` or `music.youtube.com`). */
        std::string Host;
        /** Extra `context.client` fields (device, OS). */
        nlohmann::json ExtraClientFields = nlohmann::json::object();
        /**
         * True if this client accepts account cookies. When false, the session is never sent:
         * the account must not be presented through a client it doesn't use.
         */
        bool bSupportsCookies = false;
        /** True if its stream URLs need the player JS (sig/n). False: URLs are used as given. */
        bool bRequiresJsPlayer = false;
    };

    /** @brief The client profiles the resolver knows. */
    namespace ClientProfiles {
        /**
         * @brief YouTube VR (Android, Quest 3). No PoToken and no player JS needed; no account
         *        cookies; "made for kids" videos are not served.
         */
        inline const ClientProfile& AndroidVr() {
            static const ClientProfile Profile{
                .ClientName = "ANDROID_VR",
                .ClientVersion = "1.65.10",
                .ClientNameId = 28,
                .UserAgent = "com.google.android.apps.youtube.vr.oculus/1.65.10 (Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip",
                .Host = "www.youtube.com",
                .ExtraClientFields = {{"deviceMake", "Oculus"}, {"deviceModel", "Quest 3"}, {"androidSdkVersion", 32}, {"osName", "Android"}, {"osVersion", "12L"}},
                .bSupportsCookies = false,
                .bRequiresJsPlayer = false,
            };
            return Profile;
        }
    } // namespace ClientProfiles
} // namespace unsignedhx
