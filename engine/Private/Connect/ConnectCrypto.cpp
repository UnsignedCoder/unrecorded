#include "engine/Public/Connect/ConnectCrypto.h"

#include <algorithm>
#include <cstdlib>
#include <format>

#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Jam/JamIdentity.h"

namespace unsignedhx {

namespace {
    std::span<const std::uint8_t> Bytes(const std::string_view Text) { return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()}; }

    /** Base64url of the first 16 bytes of SHA-256(Text). */
    std::string Id16(const std::string& Text) {
        const std::array<std::uint8_t, 32> Digest = Hash::Sha256(Bytes(Text));
        return Base64UrlEncode(std::span<const std::uint8_t>(Digest.data(), 16));
    }

    /** Pairing codes: Crockford base32 without I, L, O, U. */
    constexpr std::string_view CodeAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
} // namespace

void ConnectGroupKeys::Wipe() {
    SecureMemory::Zero(BoxKey.data(), BoxKey.size());
    std::fill(Token.begin(), Token.end(), '\0');
    Token.clear();
}

namespace ConnectCrypto {

Result<std::array<std::uint8_t, 32>> NewGroupSecret() {
    Result<std::vector<std::uint8_t>> Random = AesGcm::RandomBytes(SecretBytes);
    if (!Random) {
        return std::unexpected(Random.error());
    }
    std::array<std::uint8_t, 32> Out{};
    std::copy_n(Random->begin(), Out.size(), Out.begin());
    SecureMemory::Zero(Random->data(), Random->size());
    return Out;
}

Result<ConnectGroupKeys> DeriveGroup(const std::span<const std::uint8_t> Secret) {
    if (Secret.size() != SecretBytes) {
        return MakeError(ErrorCode::InvalidArgument, "a group secret is 32 bytes");
    }
    Result<std::vector<std::uint8_t>> Token = Hash::HkdfSha256(Secret, {}, "unrecorded-connect-v1 token", 32);
    Result<std::vector<std::uint8_t>> Box = Hash::HkdfSha256(Secret, {}, "unrecorded-connect-v1 box", 32);
    if (!Token || !Box) {
        return MakeError(ErrorCode::CryptoError, "HKDF failed");
    }
    ConnectGroupKeys Out;
    Out.Token = Base64UrlEncode(*Token);
    std::copy_n(Box->begin(), Out.BoxKey.size(), Out.BoxKey.begin());
    Out.GroupId = Id16("unrecorded-connect-gid\n" + Out.Token);
    SecureMemory::Zero(Token->data(), Token->size());
    SecureMemory::Zero(Box->data(), Box->size());
    return Out;
}

std::string DeviceIdFor(const std::string_view GroupId, const std::string_view PublicKeyB64) {
    return Id16(std::format("connect-did\n{}\n{}", GroupId, PublicKeyB64));
}

std::string BoxAad(const std::string_view GroupId, const std::string_view From, const std::string_view To) {
    return std::format("unrecorded-connect-box-v1\n{}\n{}\n{}", GroupId, From, To.empty() ? std::string_view("*") : To);
}

Result<nlohmann::json> Seal(const std::span<const std::uint8_t> Key, const std::string_view Aad, const std::string_view Plaintext) {
    Result<AesGcm> Cipher = AesGcm::Create(Key);
    if (!Cipher) {
        return std::unexpected(Cipher.error());
    }
    Result<std::vector<std::uint8_t>> Nonce = AesGcm::RandomBytes(AesGcm::NonceBytes);
    if (!Nonce) {
        return std::unexpected(Nonce.error());
    }
    Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(*Nonce, Bytes(Aad), Bytes(Plaintext));
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    return nlohmann::json{{"n", Base64UrlEncode(*Nonce)}, {"c", Base64UrlEncode(*Sealed)}};
}

Result<std::string> Open(const std::span<const std::uint8_t> Key, const std::string_view Aad, const nlohmann::json& Box) {
    if (!Box.is_object() || !Box.contains("n") || !Box.contains("c") || !Box["n"].is_string() || !Box["c"].is_string()) {
        return MakeError(ErrorCode::InvalidArgument, "not a sealed box");
    }
    Result<std::vector<std::uint8_t>> Nonce = Base64UrlDecode(Box["n"].get<std::string>());
    Result<std::vector<std::uint8_t>> Sealed = Base64UrlDecode(Box["c"].get<std::string>());
    if (!Nonce || !Sealed || Nonce->size() != AesGcm::NonceBytes || Sealed->size() < AesGcm::TagBytes) {
        return MakeError(ErrorCode::InvalidArgument, "bad sealed box encoding");
    }
    Result<AesGcm> Cipher = AesGcm::Create(Key);
    if (!Cipher) {
        return std::unexpected(Cipher.error());
    }
    Result<std::vector<std::uint8_t>> Plain = Cipher->Open(*Nonce, Bytes(Aad), *Sealed);
    if (!Plain) {
        return std::unexpected(Plain.error());
    }
    return std::string(Plain->begin(), Plain->end());
}

std::string Commitment(const X25519::PublicKey& PublicKey, const std::span<const std::uint8_t> Nonce) {
    std::vector<std::uint8_t> Input;
    constexpr std::string_view Prefix = "unrecorded-connect-commit-v1\n";
    Input.insert(Input.end(), Prefix.begin(), Prefix.end());
    Input.insert(Input.end(), PublicKey.begin(), PublicKey.end());
    Input.insert(Input.end(), Nonce.begin(), Nonce.end());
    return Base64UrlEncode(Hash::Sha256(Input));
}

Result<ConnectPairSecrets> PairSecrets(const X25519::PublicKey& Shared, const std::string_view PairId, const X25519::PublicKey& InviterPub,
                                       const X25519::PublicKey& JoinerPub, const std::span<const std::uint8_t> JoinerNonce) {
    std::vector<std::uint8_t> Transcript;
    const std::string Prefix = std::format("unrecorded-connect-pair-v1\n{}\n", PairId);
    Transcript.insert(Transcript.end(), Prefix.begin(), Prefix.end());
    Transcript.insert(Transcript.end(), InviterPub.begin(), InviterPub.end());
    Transcript.insert(Transcript.end(), JoinerPub.begin(), JoinerPub.end());
    Transcript.insert(Transcript.end(), JoinerNonce.begin(), JoinerNonce.end());
    const std::array<std::uint8_t, 32> Th = Hash::Sha256(Transcript);
    Result<std::vector<std::uint8_t>> Key = Hash::HkdfSha256(Shared, Th, "unrecorded-connect-v1 pair key", 32);
    Result<std::vector<std::uint8_t>> Sas = Hash::HkdfSha256(Shared, Th, "unrecorded-connect-v1 sas", 4);
    if (!Key || !Sas) {
        return MakeError(ErrorCode::CryptoError, "HKDF failed");
    }
    ConnectPairSecrets Out;
    std::copy_n(Key->begin(), Out.Key.size(), Out.Key.begin());
    SecureMemory::Zero(Key->data(), Key->size());
    const std::uint32_t N = (std::uint32_t{(*Sas)[0]} << 24) | (std::uint32_t{(*Sas)[1]} << 16) | (std::uint32_t{(*Sas)[2]} << 8) | std::uint32_t{(*Sas)[3]};
    Out.Sas = std::format("{:06}", N % 1'000'000u);
    return Out;
}

std::optional<std::string> NormaliseCode(const std::string_view Text) {
    std::string Out;
    for (char C : Text) {
        if (C == ' ' || C == '-' || C == '\t') {
            continue;
        }
        if (C >= 'a' && C <= 'z') {
            C = static_cast<char>(C - 'a' + 'A');
        }
        if (C == 'O') {
            C = '0';
        } else if (C == 'I' || C == 'L') {
            C = '1';
        }
        if (CodeAlphabet.find(C) == std::string_view::npos || Out.size() >= 8) {
            return std::nullopt;
        }
        Out += C;
    }
    if (Out.size() != 8) {
        return std::nullopt;
    }
    return Out;
}

std::string FormatCode(const std::string_view Code) {
    if (Code.size() != 8) {
        return std::string(Code);
    }
    return std::format("{}-{}", Code.substr(0, 4), Code.substr(4));
}

Result<std::string> NewBootId() {
    Result<std::vector<std::uint8_t>> Random = AesGcm::RandomBytes(8);
    if (!Random) {
        return std::unexpected(Random.error());
    }
    return Base64UrlEncode(*Random);
}

std::string Envelope(const std::string_view Boot, const std::uint64_t N, const std::int64_t ServerTimeMs, const std::string_view Kind, const nlohmann::json& Body) {
    const nlohmann::json E = {{"v", 1}, {"boot", Boot}, {"n", N}, {"t", std::max<std::int64_t>(0, ServerTimeMs)}, {"kind", Kind}, {"body", Body}};
    return E.dump();
}

} // namespace ConnectCrypto

bool ConnectReplayGuard::Accept(const std::string& From, const std::string& Boot, const std::uint64_t N, const std::int64_t T, const std::int64_t ServerNowMs) {
    if (std::llabs(T - ServerNowMs) > MaxSkewMs) {
        return false;
    }
    Sender& S = Last[From];
    if (S.Boot == Boot) {
        if (N <= S.N) {
            return false;
        }
        S.N = N;
        S.LastAcceptedMs = ServerNowMs;
        return true;
    }
    // A new boot of that device. A boot it already left behind is a replay: refuse it.
    if (std::find(S.OldBoots.begin(), S.OldBoots.end(), Boot) != S.OldBoots.end()) {
        return false;
    }
    if (!S.Boot.empty()) {
        S.OldBoots.push_back(S.Boot);
        if (S.OldBoots.size() > MaxOldBoots) {
            S.OldBoots.erase(S.OldBoots.begin());
        }
    }
    S.Boot = Boot;
    S.N = N;
    S.LastAcceptedMs = ServerNowMs;
    return true;
}

void ConnectReplayGuard::Prune(const std::int64_t ServerNowMs) {
    // A message we accepted at A carried t <= A + MaxSkewMs, so a replay of it fails the clock check
    // once now > A + 2 * MaxSkewMs. ForgetAfterMs (3x) leaves a margin for clock-sync corrections.
    std::erase_if(Last, [ServerNowMs](const auto& Entry) { return ServerNowMs - Entry.second.LastAcceptedMs > ForgetAfterMs; });
}

} // namespace unsignedhx
