#include "engine/Public/Auth/CookieJar.h"

#include <algorithm>
#include <charconv>
#include <vector>

#include <nlohmann/json.hpp>

namespace unsignedhx {

void CookieJar::Set(std::string Name, std::string Value) {
    Cookies.insert_or_assign(std::move(Name), std::move(Value));
}

std::optional<std::string> CookieJar::Get(const std::string_view Name) const {
    if (const auto It = Cookies.find(Name); It != Cookies.end()) {
        return It->second;
    }
    return std::nullopt;
}

bool CookieJar::HasSignedInSession() const {
    const bool bHasApisid = Cookies.contains("SAPISID") || Cookies.contains("__Secure-3PAPISID");
    const bool bHasSession = Cookies.contains("SID") || Cookies.contains("__Secure-1PSID") || Cookies.contains("__Secure-3PSID");
    return bHasApisid && bHasSession;
}

namespace {
    /** A control character (CR, LF and NUL included) never belongs in a header line. */
    bool IsControl(const char C) {
        const auto Byte = static_cast<unsigned char>(C);
        return Byte < 0x20 || Byte == 0x7F;
    }

    /**
     * True if the pair can sit in a Cookie header as one cookie: ';' would start another
     * cookie and CR/LF another header line (ADR-0238). Names also can't hold '=' or spaces.
     */
    bool IsHeaderSafe(const std::string_view Name, const std::string_view Value) {
        const auto BadInName = [](const char C) { return IsControl(C) || C == ';' || C == '=' || C == ' '; };
        const auto BadInValue = [](const char C) { return IsControl(C) || C == ';'; };
        return !Name.empty() && std::ranges::none_of(Name, BadInName) && std::ranges::none_of(Value, BadInValue);
    }
} // namespace

std::string CookieJar::ToHeader() const {
    std::string Header;
    for (const auto& [Name, Value] : Cookies) {
        if (!IsHeaderSafe(Name, Value)) {
            continue; // an imported or stored cookie must not smuggle extra cookies or headers
        }
        if (!Header.empty()) {
            Header += "; ";
        }
        Header += Name;
        Header += '=';
        Header += Value;
    }
    return Header;
}

nlohmann::json CookieJar::ToJson() const {
    nlohmann::json Json = nlohmann::json::object();
    for (const auto& [Name, Value] : Cookies) {
        Json[Name] = Value;
    }
    return Json;
}

CookieJar CookieJar::FromJson(const nlohmann::json& Json) {
    CookieJar Jar;
    if (!Json.is_object()) {
        return Jar;
    }
    for (const auto& [Name, Value] : Json.items()) {
        if (Value.is_string()) {
            Jar.Set(Name, Value.get<std::string>());
        }
    }
    return Jar;
}

bool CookieJar::IsAllowedDomain(std::string_view Domain) {
    if (Domain.starts_with('.')) {
        Domain.remove_prefix(1);
    }
    const auto IsOrEndsWith = [Domain](const std::string_view Root) {
        return Domain == Root || (Domain.size() > Root.size() && Domain.ends_with(Root) && Domain[Domain.size() - Root.size() - 1] == '.');
    };
    // youtube.com only: Google-account cookies (accounts.google.com, .google.com: LSID,
    // __Host-GAPS, OSID, ...) are never sent to YouTube by a browser, and same-name cookies
    // there (SID, SAPISID) would overwrite YouTube's. YouTube's session lives on .youtube.com.
    return IsOrEndsWith("youtube.com");
}

std::optional<std::int64_t> CookieJar::ParseExpiry(const std::string_view Text) {
    // Whole seconds, optionally followed by a fraction some exporters write ("1767225600.5"),
    // which is dropped. No sign, no spaces, no other trailing text, no overflow: before, an
    // unchecked from_chars read "abc" and an overflowing number as 0 and "-5" as -5 (both kept
    // as a session cookie that never expires), and "123abc" as 123. Empty is a session cookie: Python's
    // MozillaCookieJar and yt-dlp write "" for one.
    if (Text.empty()) {
        return 0;
    }
    const std::size_t Dot = Text.find('.');
    const std::string_view Whole = Text.substr(0, Dot);
    if (Whole.empty() || Whole.find_first_not_of("0123456789") != std::string_view::npos) {
        return std::nullopt;
    }
    if (Dot != std::string_view::npos) {
        const std::string_view Fraction = Text.substr(Dot + 1);
        if (Fraction.empty() || Fraction.find_first_not_of("0123456789") != std::string_view::npos) {
            return std::nullopt;
        }
    }
    std::int64_t Value = 0;
    const auto [Ptr, Ec] = std::from_chars(Whole.data(), Whole.data() + Whole.size(), Value);
    if (Ec != std::errc{} || Ptr != Whole.data() + Whole.size()) {
        return std::nullopt; // out of range
    }
    return Value;
}

Result<CookieJar> CookieJar::ParseNetscapeFile(const std::string_view Content, const std::int64_t NowUnixSeconds) {
    CookieJar Jar;
    std::size_t LineStart = 0;
    while (LineStart <= Content.size()) {
        std::size_t LineEnd = Content.find('\n', LineStart);
        if (LineEnd == std::string_view::npos) {
            LineEnd = Content.size();
        }
        std::string_view Line = Content.substr(LineStart, LineEnd - LineStart);
        LineStart = LineEnd + 1;
        if (!Line.empty() && Line.back() == '\r') {
            Line.remove_suffix(1);
        }
        if (Line.starts_with("#HttpOnly_")) {
            Line.remove_prefix(10);
        } else if (Line.empty() || Line.starts_with('#')) {
            continue;
        }

        std::vector<std::string_view> Fields;
        std::size_t FieldStart = 0;
        while (Fields.size() < 7) {
            const std::size_t Tab = Line.find('\t', FieldStart);
            if (Fields.size() == 6 || Tab == std::string_view::npos) {
                Fields.push_back(Line.substr(FieldStart)); // value may legally contain tabs? keep the rest
                break;
            }
            Fields.push_back(Line.substr(FieldStart, Tab - FieldStart));
            FieldStart = Tab + 1;
        }
        if (Fields.size() != 7 || !IsAllowedDomain(Fields[0]) || Fields[5].empty()) {
            continue;
        }
        const std::optional<std::int64_t> Expiry = ParseExpiry(Fields[4]);
        if (!Expiry) {
            continue; // unreadable expiry: an invalid line, not a session cookie (ADR-0236)
        }
        if (*Expiry > 0 && *Expiry < NowUnixSeconds) {
            continue; // expired
        }
        Jar.Set(std::string(Fields[5]), std::string(Fields[6]));
    }

    if (Jar.IsEmpty()) {
        return MakeError(ErrorCode::ParseError, "no YouTube cookies found in the file");
    }
    return Jar;
}

} // namespace unsignedhx
