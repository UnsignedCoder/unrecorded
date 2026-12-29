#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace unsignedhx::UrlHost {
    // Host checks shared by the sign-in and fallback-player allowlists (UTF-8, ADR-0251). Only
    // ASCII letters are lower-cased: a host with any other byte can't equal one of our ASCII
    // roots, so it is refused rather than folded (a wide towlower once mapped U+212A KELVIN SIGN
    // to 'k').

    /**
     * @brief Lower-cased host of an https URL, without the port.
     * @return Empty if the scheme isn't https (any case), the host is empty, or the authority has
     *         userinfo (`https://google.com@evil.example`) or a backslash.
     */
    inline std::string HttpsHost(const std::string_view Url) {
        constexpr std::string_view Scheme = "https://";
        if (Url.size() <= Scheme.size()) {
            return {};
        }
        for (std::size_t Index = 0; Index < Scheme.size(); ++Index) {
            char Character = Url[Index];
            if (Character >= 'A' && Character <= 'Z') {
                Character = static_cast<char>(Character - 'A' + 'a');
            }
            if (Character != Scheme[Index]) {
                return {};
            }
        }
        std::string_view Rest = Url.substr(Scheme.size());
        Rest = Rest.substr(0, Rest.find_first_of("/?#"));
        if (Rest.find('@') != std::string_view::npos || Rest.find('\\') != std::string_view::npos) {
            return {};
        }
        Rest = Rest.substr(0, Rest.find(':'));
        std::string Host(Rest);
        for (char& Character : Host) {
            if (Character >= 'A' && Character <= 'Z') {
                Character = static_cast<char>(Character - 'A' + 'a');
            }
        }
        return Host;
    }

    /** @brief True if Host is Root or a subdomain of it (`a.b.root`), never `evilroot`. */
    inline bool IsOrSubdomainOf(const std::string_view Host, const std::string_view Root) {
        return Host == Root || (Host.size() > Root.size() && Host.ends_with(Root) && Host[Host.size() - Root.size() - 1] == '.');
    }
} // namespace unsignedhx::UrlHost
