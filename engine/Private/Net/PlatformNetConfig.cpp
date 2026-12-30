#include "engine/Public/Net/PlatformNetConfig.h"

#include <algorithm>
#include <mutex>

namespace unsignedhx {

namespace {
    std::mutex ConfigMutex;
    std::shared_ptr<const std::string> CaBundle;
    std::optional<PlatformProxy> ProxyOverride;

    constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string Base64(std::span<const std::uint8_t> Bytes) {
        std::string Out;
        Out.reserve((Bytes.size() + 2) / 3 * 4);
        std::size_t I = 0;
        for (; I + 3 <= Bytes.size(); I += 3) {
            const std::uint32_t V = (std::uint32_t{Bytes[I]} << 16) | (std::uint32_t{Bytes[I + 1]} << 8) | Bytes[I + 2];
            Out += Alphabet[(V >> 18) & 63];
            Out += Alphabet[(V >> 12) & 63];
            Out += Alphabet[(V >> 6) & 63];
            Out += Alphabet[V & 63];
        }
        if (const std::size_t Rest = Bytes.size() - I; Rest > 0) {
            std::uint32_t V = std::uint32_t{Bytes[I]} << 16;
            if (Rest == 2) {
                V |= std::uint32_t{Bytes[I + 1]} << 8;
            }
            Out += Alphabet[(V >> 18) & 63];
            Out += Alphabet[(V >> 12) & 63];
            Out += Rest == 2 ? Alphabet[(V >> 6) & 63] : '=';
            Out += '=';
        }
        return Out;
    }

    bool IsHostChar(const char C) {
        return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '.' || C == '-' || C == ':';
    }
} // namespace

void PlatformNetConfig::SetCaBundlePem(std::string Pem) {
    std::shared_ptr<const std::string> Next = Pem.empty() ? nullptr : std::make_shared<const std::string>(std::move(Pem));
    std::scoped_lock Lock(ConfigMutex);
    CaBundle = std::move(Next);
}

std::shared_ptr<const std::string> PlatformNetConfig::GetCaBundlePem() {
    std::scoped_lock Lock(ConfigMutex);
    return CaBundle;
}

void PlatformNetConfig::SetProxy(std::optional<PlatformProxy> Proxy) {
    std::scoped_lock Lock(ConfigMutex);
    ProxyOverride = std::move(Proxy);
}

std::optional<PlatformProxy> PlatformNetConfig::GetProxy() {
    std::scoped_lock Lock(ConfigMutex);
    return ProxyOverride;
}

void PlatformNetConfig::Reset() {
    std::scoped_lock Lock(ConfigMutex);
    CaBundle.reset();
    ProxyOverride.reset();
}

std::string PlatformNetConfig::DerCertificatesToPem(const std::span<const std::vector<std::uint8_t>> Certificates, int& OutSkipped) {
    OutSkipped = 0;
    std::string Out;
    for (const std::vector<std::uint8_t>& Der : Certificates) {
        // A certificate is a DER SEQUENCE (0x30) with a long-form length; anything else is not one.
        if (Der.size() < 16 || Der.size() > 64 * 1024 || Der[0] != 0x30) {
            ++OutSkipped;
            continue;
        }
        const std::string Body = Base64(Der);
        Out += "-----BEGIN CERTIFICATE-----\n";
        for (std::size_t Pos = 0; Pos < Body.size(); Pos += 64) {
            Out.append(Body, Pos, 64);
            Out += '\n';
        }
        Out += "-----END CERTIFICATE-----\n";
    }
    return Out;
}

std::string PlatformNetConfig::AndroidExclusionsToNoProxy(const std::span<const std::string> Exclusions) {
    std::vector<std::string> Hosts;
    for (std::string Entry : Exclusions) {
        Entry.erase(Entry.begin(), std::find_if(Entry.begin(), Entry.end(), [](const char C) { return C != ' '; }));
        while (!Entry.empty() && Entry.back() == ' ') {
            Entry.pop_back();
        }
        if (Entry.starts_with("*.")) {
            Entry.erase(0, 1); // "*.corp.example" -> ".corp.example"
        }
        if (Entry.empty() || Entry.find('*') != std::string::npos || !std::ranges::all_of(Entry, IsHostChar)) {
            continue;
        }
        if (std::ranges::count(Entry, ':') == 1) {
            continue; // "host:port": curl's list has no ports; an IPv6 literal has two or more colons
        }
        std::ranges::transform(Entry, Entry.begin(), [](const char C) { return (C >= 'A' && C <= 'Z') ? static_cast<char>(C - 'A' + 'a') : C; });
        if (std::ranges::find(Hosts, Entry) == Hosts.end()) {
            Hosts.push_back(std::move(Entry));
        }
    }
    std::string Out;
    for (const std::string& Host : Hosts) {
        Out += Out.empty() ? Host : "," + Host;
    }
    return Out;
}

std::string PlatformNetConfig::FormatProxy(const std::string_view Host, const int Port) {
    if (Host.empty() || Host.size() > 253 || Port < 1 || Port > 65535 || !std::ranges::all_of(Host, IsHostChar)) {
        return {};
    }
    const bool bIpv6 = std::ranges::count(Host, ':') >= 2;
    if (!bIpv6 && Host.find(':') != std::string_view::npos) {
        return {}; // "host:port" in the host field
    }
    return bIpv6 ? "[" + std::string(Host) + "]:" + std::to_string(Port) : std::string(Host) + ":" + std::to_string(Port);
}

} // namespace unsignedhx
