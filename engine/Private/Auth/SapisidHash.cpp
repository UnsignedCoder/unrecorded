#include "engine/Public/Auth/SapisidHash.h"

#include <format>

#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx::SapisidHash {

std::string ComputePart(const std::string_view Scheme, const std::string_view CookieValue, const std::string_view Origin, const std::int64_t UnixSeconds) {
    const std::string Input = std::format("{} {} {}", UnixSeconds, CookieValue, Origin);
    return std::format("{} {}_{}", Scheme, UnixSeconds, Hash::ToHex(Hash::Sha1(Input)));
}

std::string BuildAuthorization(const CookieJar& Jar, const std::string_view Origin, const std::int64_t UnixSeconds) {
    std::string Header;
    const auto Append = [&](const std::string_view Scheme, const std::optional<std::string>& Value) {
        if (!Value || Value->empty()) {
            return;
        }
        if (!Header.empty()) {
            Header += ' ';
        }
        Header += ComputePart(Scheme, *Value, Origin, UnixSeconds);
    };

    // Browsers set SAPISID == __Secure-3PAPISID; fall back to the latter if the plain one is absent.
    std::optional<std::string> Sapisid = Jar.Get("SAPISID");
    if (!Sapisid) {
        Sapisid = Jar.Get("__Secure-3PAPISID");
    }
    Append("SAPISIDHASH", Sapisid);
    Append("SAPISID1PHASH", Jar.Get("__Secure-1PAPISID"));
    Append("SAPISID3PHASH", Jar.Get("__Secure-3PAPISID"));
    return Header;
}

} // namespace unsignedhx::SapisidHash
