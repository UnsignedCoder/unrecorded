#include "engine/Public/Jam/JamServerAuth.h"

#include <algorithm>
#include <array>
#include <format>

#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Ed25519.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Jam/JamIdentity.h"

namespace unsignedhx::JamServerAuth {

namespace {
    Result<JamServerAuthResult> Fail(const std::string_view Check) { return MakeError(ErrorCode::CryptoError, std::string(Check)); }

    bool IsHex64(const std::string_view S) {
        return S.size() == 64 && std::ranges::all_of(S, [](const char C) { return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f'); });
    }

    template <std::size_t N>
    bool DecodeExact(const std::string_view B64, std::array<std::uint8_t, N>& Out) {
        Result<std::vector<std::uint8_t>> Bytes = Base64UrlDecode(B64);
        if (!Bytes || Bytes->size() != N || Base64UrlEncode(*Bytes) != B64) {
            return false;
        }
        std::ranges::copy(*Bytes, Out.begin());
        return true;
    }
} // namespace

std::string SigningInput(const std::string_view Context, const std::string_view ServerId, const std::string_view SessionId, const std::string_view Nonce,
                         const std::span<const std::string> CertHashes) {
    std::string Out = std::format("{}\n{}\n{}\n{}\n{}\n", Prefix, Context, ServerId, SessionId, Nonce);
    for (std::size_t I = 0; I < CertHashes.size(); ++I) {
        if (I > 0) {
            Out += ',';
        }
        Out += CertHashes[I];
    }
    return Out;
}

Result<std::string> NewNonce() {
    Result<std::vector<std::uint8_t>> Bytes = AesGcm::RandomBytes(32);
    if (!Bytes) {
        return std::unexpected(Bytes.error());
    }
    return Base64UrlEncode(*Bytes);
}

Result<JamServerAuthResult> Verify(const JamServerTrust& Trust, const std::string_view Context, const std::string_view SessionId, const std::string_view Nonce,
                                   const std::string_view ObservedCertSha256, const bool bTls, const nlohmann::json& Proof) {
    if (!Trust.IsPinned()) {
        return Fail("no pinned key for this server");
    }
    if (!Proof.is_object() || !Proof.contains("server_id") || !Proof.contains("public_key") || !Proof.contains("signature") || !Proof.contains("tls_cert_sha256")
        || !Proof["server_id"].is_string() || !Proof["public_key"].is_string() || !Proof["signature"].is_string() || !Proof["tls_cert_sha256"].is_array()) {
        return Fail("malformed proof");
    }
    JamServerAuthResult Out;
    Out.ServerId = Proof["server_id"].get<std::string>();
    Out.PublicKey = Proof["public_key"].get<std::string>();
    for (const nlohmann::json& One : Proof["tls_cert_sha256"]) {
        if (!One.is_string() || !IsHex64(One.get<std::string>()) || Out.TlsCertSha256.size() >= 4) {
            return Fail("malformed certificate list");
        }
        Out.TlsCertSha256.push_back(One.get<std::string>());
    }
    // The key must be one we pinned for this server: a valid signature by any other key means nothing.
    if (std::ranges::find(Trust.PinnedKeys, Out.PublicKey) == Trust.PinnedKeys.end()) {
        return Fail("signing key is not pinned for this server");
    }
    if (!Trust.ServerId.empty() && Out.ServerId != Trust.ServerId) {
        return Fail("proof names another server id");
    }
    Ed25519::PublicKey Key{};
    Ed25519::Signature Sig{};
    if (!DecodeExact(Out.PublicKey, Key) || !DecodeExact(Proof["signature"].get<std::string>(), Sig)) {
        return Fail("malformed key or signature");
    }
    const std::string Input = SigningInput(Context, Out.ServerId, SessionId, Nonce, Out.TlsCertSha256);
    if (!Ed25519::Verify(Key, std::span(reinterpret_cast<const std::uint8_t*>(Input.data()), Input.size()), Sig)) {
        return Fail("bad signature");
    }
    // Channel binding: the certificate we were served must be one the key holder vouched for.
    if (bTls) {
        if (ObservedCertSha256.empty()) {
            return Fail("TLS certificate unavailable");
        }
        if (Out.TlsCertSha256.empty()) {
            if (Trust.bRequireChannelBinding) {
                return Fail("proof not bound to a TLS certificate");
            }
        } else if (std::ranges::find(Out.TlsCertSha256, ObservedCertSha256) == Out.TlsCertSha256.end()) {
            return Fail("TLS certificate not vouched for by the server key");
        } else {
            Out.bChannelBound = true;
        }
    } else if (Trust.bRequireChannelBinding) {
        return Fail("not a TLS connection");
    }
    return Out;
}

bool CertificateMatches(const JamServerAuthResult& Verified, const std::string_view ObservedCertSha256, const bool bTls) {
    if (!bTls || Verified.TlsCertSha256.empty()) {
        return true;
    }
    return std::ranges::find(Verified.TlsCertSha256, ObservedCertSha256) != Verified.TlsCertSha256.end();
}

std::string Fingerprint(const std::string_view PublicKeyB64) {
    Result<std::vector<std::uint8_t>> Raw = Base64UrlDecode(PublicKeyB64);
    if (!Raw) {
        return {};
    }
    const std::string Hex = Hash::ToHex(Hash::Sha256(*Raw)).substr(0, 16);
    return std::format("{} {} {} {}", Hex.substr(0, 4), Hex.substr(4, 4), Hex.substr(8, 4), Hex.substr(12, 4));
}

Result<std::vector<std::string>> ParsePinnedKeys(const std::string_view Text) {
    std::vector<std::string> Keys;
    std::string Current;
    const auto Flush = [&]() -> bool {
        if (Current.empty()) {
            return true;
        }
        Ed25519::PublicKey Key{};
        if (!DecodeExact(Current, Key)) {
            return false;
        }
        if (std::ranges::find(Keys, Current) == Keys.end()) {
            Keys.push_back(Current);
        }
        Current.clear();
        return true;
    };
    for (const char C : Text) {
        if (C == ',' || C == ' ' || C == '\t' || C == '\n' || C == '\r') {
            if (!Flush()) {
                return MakeError(ErrorCode::InvalidArgument, "A server key is 43 characters of base64url (the server prints it at setup).");
            }
            continue;
        }
        Current += C;
    }
    if (!Flush()) {
        return MakeError(ErrorCode::InvalidArgument, "A server key is 43 characters of base64url (the server prints it at setup).");
    }
    if (Keys.size() > 2) {
        return MakeError(ErrorCode::InvalidArgument, "At most two server keys (the current one and the next).");
    }
    return Keys;
}

} // namespace unsignedhx::JamServerAuth
