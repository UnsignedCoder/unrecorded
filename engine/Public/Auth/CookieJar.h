#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The Google session cookies the engine signs requests with.
     *
     * Only cookies for youtube.com and google.com domains are kept. Everything else in an
     * imported cookie file is dropped. Values are secrets: never log them, never hand this
     * object to the UI layer.
     *
     * @warning Holds credentials in memory. Keep its lifetime inside the auth subsystem.
     * @see CredentialStore (encrypted at rest), SapisidHash
     */
    class CookieJar {
    public:
        /** @brief Adds or replaces a cookie. Names are case-sensitive, as in HTTP. */
        void Set(std::string Name, std::string Value);
        /** @brief Cookie value, if present. */
        std::optional<std::string> Get(std::string_view Name) const;
        /** @brief True when there are no cookies. */
        bool IsEmpty() const { return Cookies.empty(); }
        /** @brief Number of cookies. */
        std::size_t Size() const { return Cookies.size(); }
        /** @brief Drops every cookie. */
        void Clear() { Cookies.clear(); }

        /**
         * @brief True if the jar holds what an authenticated InnerTube call needs:
         *        SAPISID (or __Secure-3PAPISID) plus at least one session id cookie.
         */
        bool HasSignedInSession() const;

        /** @brief "a=1; b=2" form for the Cookie request header. */
        std::string ToHeader() const;

        /** @brief {"name": "value", ...}, the CredentialStore's plaintext form (encrypted before it reaches disk). */
        nlohmann::json ToJson() const;
        /** @brief Inverse of ToJson(); ignores non-string values. */
        static CookieJar FromJson(const nlohmann::json& Json);

        /**
         * @brief Parses a Netscape/Mozilla cookies.txt export (the format browser
         *        "export cookies" extensions and yt-dlp use).
         *
         * Lines are `domain \t includeSubdomains \t path \t secure \t expiry \t name \t value`.
         * `#HttpOnly_` prefixed lines are real cookies, other `#` lines are comments.
         * Expired cookies (expiry > 0 and < NowUnixSeconds) and foreign domains are skipped.
         * @return The jar, or ParseError if no YouTube/Google cookies were found.
         */
        static Result<CookieJar> ParseNetscapeFile(std::string_view Content, std::int64_t NowUnixSeconds);

        /** @brief True for domains we accept cookies from (youtube.com, google.com and subdomains). */
        static bool IsAllowedDomain(std::string_view Domain);

    private:
        /** name -> value */
        std::map<std::string, std::string, std::less<>> Cookies;
    };
} // namespace unsignedhx
