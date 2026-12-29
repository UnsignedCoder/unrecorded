#include "engine/Public/Connect/ConnectPairing.h"

#include <algorithm>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamProtocol.h"

namespace unsignedhx {

namespace {
    /** Constant-time comparison of two equal-length strings (the commitment check). */
    bool SameText(const std::string_view A, const std::string_view B) {
        if (A.size() != B.size()) {
            return false;
        }
        unsigned char Diff = 0;
        for (std::size_t I = 0; I < A.size(); ++I) {
            Diff |= static_cast<unsigned char>(A[I] ^ B[I]);
        }
        return Diff == 0;
    }
} // namespace

Result<X25519::PublicKey> ParseX25519Key(const std::string_view Text) {
    Result<std::vector<std::uint8_t>> Raw = Base64UrlDecode(Text);
    if (!Raw || Raw->size() != 32 || Base64UrlEncode(*Raw) != Text) {
        return MakeError(ErrorCode::InvalidArgument, "not an X25519 key");
    }
    X25519::PublicKey Out{};
    std::copy_n(Raw->begin(), Out.size(), Out.begin());
    return Out;
}

// --- Inviter ---

ConnectInviterPairing::~ConnectInviterPairing() {
    SecureMemory::Zero(Private.data(), Private.size());
    SecureMemory::Zero(Secrets.Key.data(), Secrets.Key.size());
}

Result<std::string> ConnectInviterPairing::OnRequest(const std::string_view Commitment) {
    if (Current != Stage::CodeShown) {
        return MakeError(ErrorCode::InvalidState, "pairing request out of order");
    }
    Result<X25519::PrivateKey> Key = X25519::GeneratePrivateKey();
    if (!Key) {
        Current = Stage::Failed;
        return std::unexpected(Key.error());
    }
    Private = *Key;
    SecureMemory::Zero(Key->data(), Key->size());
    Public = X25519::DerivePublicKey(Private);
    CommitmentB64 = std::string(Commitment);
    Current = Stage::KeySent;
    return Base64UrlEncode(Public);
}

Result<ConnectPeerInfo> ConnectInviterPairing::OnReveal(const std::string_view JoinerPublicKey, const std::string_view NonceB64, const nlohmann::json& InfoBox) {
    if (Current != Stage::KeySent) {
        return MakeError(ErrorCode::InvalidState, "pairing reveal out of order");
    }
    // Whatever happens below, this attempt can't be answered twice.
    Current = Stage::Failed;
    Result<X25519::PublicKey> Theirs = ParseX25519Key(JoinerPublicKey);
    Result<std::vector<std::uint8_t>> Nonce = Base64UrlDecode(NonceB64);
    if (!Theirs || !Nonce || Nonce->size() != 16) {
        return MakeError(ErrorCode::CryptoError, "bad reveal");
    }
    if (!SameText(ConnectCrypto::Commitment(*Theirs, *Nonce), CommitmentB64)) {
        return MakeError(ErrorCode::CryptoError, "the revealed key doesn't match the commitment");
    }
    Result<X25519::PublicKey> Shared = X25519::SharedSecret(Private, *Theirs);
    if (!Shared) {
        return std::unexpected(Shared.error());
    }
    Result<ConnectPairSecrets> Derived = ConnectCrypto::PairSecrets(*Shared, PairId, Public, *Theirs, *Nonce);
    SecureMemory::Zero(Shared->data(), Shared->size());
    if (!Derived) {
        return std::unexpected(Derived.error());
    }
    Secrets = *Derived;
    SecureMemory::Zero(Derived->Key.data(), Derived->Key.size());
    Result<std::string> Plain = ConnectCrypto::Open(Secrets.Key, ConnectCrypto::PairInfoAad, InfoBox);
    if (!Plain) {
        return MakeError(ErrorCode::CryptoError, "the new device's info didn't open");
    }
    Result<nlohmann::json> Info = ParseJson(*Plain, JsonLimits{.MaxDepth = 4, .MaxBytes = 4096});
    if (!Info || !JamProtocol::Validate("connect_e2e", "PairInfo", *Info)) {
        return MakeError(ErrorCode::SchemaViolation, "the new device's info is malformed");
    }
    Current = Stage::AwaitingApproval;
    return ConnectPeerInfo{.Name = (*Info)["name"].get<std::string>(), .Type = DeviceTypeFromWire((*Info)["type"].get<std::string>())};
}

Result<nlohmann::json> ConnectInviterPairing::Grant(const std::span<const std::uint8_t> GroupSecret, const std::string_view OurName) {
    if (Current != Stage::AwaitingApproval) {
        return MakeError(ErrorCode::InvalidState, "nothing to approve");
    }
    if (GroupSecret.size() != ConnectCrypto::SecretBytes) {
        return MakeError(ErrorCode::InvalidArgument, "a group secret is 32 bytes");
    }
    std::string Name(OurName.substr(0, 64));
    if (Name.empty()) {
        Name = "Unrecorded";
    }
    // Every copy of the secret's text is wiped, not only the dump: the encoded string and the
    // JSON object's own copy would otherwise go back to the heap intact (ADR-0238).
    std::string SecretText = Base64UrlEncode(GroupSecret);
    nlohmann::json Doc = {{"group_secret", SecretText}, {"name", Name}};
    SecureMemory::Zero(SecretText.data(), SecretText.size());
    std::string Plain = Doc.dump();
    std::string& Held = Doc["group_secret"].get_ref<std::string&>();
    SecureMemory::Zero(Held.data(), Held.size());
    Result<nlohmann::json> Box = ConnectCrypto::Seal(Secrets.Key, ConnectCrypto::PairGrantAad, Plain);
    SecureMemory::Zero(Plain.data(), Plain.size());
    if (!Box) {
        Current = Stage::Failed;
        return std::unexpected(Box.error());
    }
    Current = Stage::Granted;
    SecureMemory::Zero(Secrets.Key.data(), Secrets.Key.size());
    return Box;
}

// --- Joiner ---

ConnectJoinerPairing::~ConnectJoinerPairing() {
    SecureMemory::Zero(Private.data(), Private.size());
    SecureMemory::Zero(Secrets.Key.data(), Secrets.Key.size());
}

Result<std::string> ConnectJoinerPairing::Begin() {
    Result<X25519::PrivateKey> Key = X25519::GeneratePrivateKey();
    Result<std::vector<std::uint8_t>> Random = AesGcm::RandomBytes(Nonce.size());
    if (!Key || !Random) {
        if (Key) {
            SecureMemory::Zero(Key->data(), Key->size()); // generated but never used: still a private key (ADR-0238)
        }
        Current = Stage::Failed;
        return MakeError(ErrorCode::CryptoError, "no randomness for pairing");
    }
    Private = *Key;
    SecureMemory::Zero(Key->data(), Key->size());
    std::copy_n(Random->begin(), Nonce.size(), Nonce.begin());
    Public = X25519::DerivePublicKey(Private);
    Current = Stage::Committed;
    return ConnectCrypto::Commitment(Public, Nonce);
}

Result<ConnectJoinerPairing::Reveal> ConnectJoinerPairing::OnKey(const std::string_view PairIdIn, const std::string_view InviterPublicKey, const ConnectPeerInfo& Self) {
    if (Current != Stage::Committed) {
        return MakeError(ErrorCode::InvalidState, "pairing key out of order");
    }
    Current = Stage::Failed;
    Result<X25519::PublicKey> Theirs = ParseX25519Key(InviterPublicKey);
    if (!Theirs) {
        return std::unexpected(Theirs.error());
    }
    Result<X25519::PublicKey> Shared = X25519::SharedSecret(Private, *Theirs);
    if (!Shared) {
        return std::unexpected(Shared.error());
    }
    PairId = std::string(PairIdIn);
    Result<ConnectPairSecrets> Derived = ConnectCrypto::PairSecrets(*Shared, PairId, *Theirs, Public, Nonce);
    SecureMemory::Zero(Shared->data(), Shared->size());
    if (!Derived) {
        return std::unexpected(Derived.error());
    }
    Secrets = *Derived;
    SecureMemory::Zero(Derived->Key.data(), Derived->Key.size());
    std::string Name = Self.Name.substr(0, 64);
    if (Name.empty()) {
        Name = "Unrecorded";
    }
    Result<nlohmann::json> Info = ConnectCrypto::Seal(Secrets.Key, ConnectCrypto::PairInfoAad, nlohmann::json{{"name", Name}, {"type", ToWire(Self.Type)}}.dump());
    if (!Info) {
        return std::unexpected(Info.error());
    }
    Current = Stage::Revealed;
    return Reveal{.PublicKey = Base64UrlEncode(Public), .Nonce = Base64UrlEncode(Nonce), .Info = std::move(*Info)};
}

Result<ConnectJoinerPairing::Grant> ConnectJoinerPairing::OnGranted(const nlohmann::json& GrantBox) {
    if (Current != Stage::Revealed) {
        return MakeError(ErrorCode::InvalidState, "grant out of order");
    }
    Current = Stage::Failed;
    Result<std::string> Plain = ConnectCrypto::Open(Secrets.Key, ConnectCrypto::PairGrantAad, GrantBox);
    SecureMemory::Zero(Secrets.Key.data(), Secrets.Key.size());
    if (!Plain) {
        return MakeError(ErrorCode::CryptoError, "the grant didn't open");
    }
    Result<nlohmann::json> Doc = ParseJson(*Plain, JsonLimits{.MaxDepth = 4, .MaxBytes = 4096});
    SecureMemory::Zero(Plain->data(), Plain->size());
    if (!Doc || !JamProtocol::Validate("connect_e2e", "PairGrant", *Doc)) {
        return MakeError(ErrorCode::SchemaViolation, "the grant is malformed");
    }
    // Decoded from the document's own string, which is then wiped in place: assigning "" would
    // free that buffer with the secret's text still in it (ADR-0238).
    std::string& SecretText = (*Doc)["group_secret"].get_ref<std::string&>();
    Result<std::vector<std::uint8_t>> Secret = Base64UrlDecode(SecretText);
    SecureMemory::Zero(SecretText.data(), SecretText.size());
    if (!Secret || Secret->size() != ConnectCrypto::SecretBytes) {
        if (Secret) {
            SecureMemory::Zero(Secret->data(), Secret->size());
        }
        return MakeError(ErrorCode::CryptoError, "the grant holds no group secret");
    }
    Grant Out;
    std::copy_n(Secret->begin(), Out.Secret.size(), Out.Secret.begin());
    SecureMemory::Zero(Secret->data(), Secret->size());
    Out.InviterName = (*Doc)["name"].get<std::string>();
    Current = Stage::Granted;
    return Out;
}

} // namespace unsignedhx
