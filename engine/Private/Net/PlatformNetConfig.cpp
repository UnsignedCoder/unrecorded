#include "engine/Public/Net/PlatformNetConfig.h"

#include <mutex>

namespace unsignedhx {

namespace {
    std::mutex ConfigMutex;
    std::shared_ptr<const std::string> CaBundle;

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

void PlatformNetConfig::Reset() {
    std::scoped_lock Lock(ConfigMutex);
    CaBundle.reset();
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

} // namespace unsignedhx
