#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/Public/Auth/CookieJar.h"

namespace unsignedhx {
    /**
     * @brief Builds the `Authorization` header Google web clients send on authenticated InnerTube calls.
     *
     * Each part is `<scheme> <ts>_<sha1hex(ts + " " + cookie + " " + origin)>`. The modern
     * web client sends up to three parts:
     *   SAPISIDHASH   from SAPISID
     *   SAPISID1PHASH from __Secure-1PAPISID
     *   SAPISID3PHASH from __Secure-3PAPISID
     * joined by spaces, emitted only for the cookies that exist.
     *
     * @see docs/engine/AUTH.md
     */
    namespace SapisidHash {
        /** @brief One part, e.g. ("SAPISIDHASH", sapisid, "https://music.youtube.com", ts). */
        std::string ComputePart(std::string_view Scheme, std::string_view CookieValue, std::string_view Origin, std::int64_t UnixSeconds);

        /**
         * @brief Full header value from the jar, or an empty string if no APISID cookie exists.
         * @param Origin Exactly "https://music.youtube.com" for YTM calls.
         */
        std::string BuildAuthorization(const CookieJar& Jar, std::string_view Origin, std::int64_t UnixSeconds);
    } // namespace SapisidHash
} // namespace unsignedhx
