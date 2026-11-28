// Server authentication on the client (ADR-0190): the signed input, proof verification (pinned
// keys, server id, context, room, nonce, TLS channel binding), fingerprints and the setting parser.
// The fixed vector was signed by Node's crypto.sign, the same code the server runs.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "engine/Public/Crypto/Ed25519.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamServerAuth.h"

using namespace unsignedhx;

namespace {
    // Node: seed = 32 x 0x07, crypto.sign(null, input, key) over NodeInput below.
    constexpr const char* NodeKey = "6kpsY-KcUgq-9VB7Ey7F-ZVHdq6-vnuSQh7qaRRG0iw";
    constexpr const char* NodeSig = "hYuY4O1AxlLigvA5ngjOzexkaWKHmP0iUlpU9DXb8Mq-5dCWbkHkS-qxmRtgpqWIer6aC79gJU1zjEJx7TG-Dw";
    constexpr const char* Session = "abcdefghijklmnopqrstuv";
    constexpr const char* Nonce = "32qtdL5idpX87vt6NxpvXvm_nNYLd5rHyY1y_tyKdkw";
    constexpr const char* Cert = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
    constexpr const char* OtherCert = "0000000000000000000000000000000000000000000000000000000000000000";

    nlohmann::json NodeProof() {
        return {{"server_id", "eu-1"}, {"public_key", NodeKey}, {"tls_cert_sha256", {Cert}}, {"signature", NodeSig}};
    }

    JamServerTrust Pinned(const std::string& Id = "eu-1", const bool bBinding = true) {
        return {.ServerId = Id, .PinnedKeys = {"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", NodeKey}, .bRequireChannelBinding = bBinding};
    }

    /** A proof signed by our own signer (for the cases the Node vector doesn't cover). */
    nlohmann::json Sign(const Ed25519::Seed& Seed, const std::string& Context, const std::string& ServerId, const std::string& SessionId, const std::string& N,
                        const std::vector<std::string>& Certs) {
        const std::string Input = JamServerAuth::SigningInput(Context, ServerId, SessionId, N, Certs);
        const Ed25519::Signature Sig = Ed25519::Sign(Seed, std::span(reinterpret_cast<const std::uint8_t*>(Input.data()), Input.size()));
        const Ed25519::PublicKey Pub = Ed25519::DerivePublicKey(Seed);
        return {{"server_id", ServerId}, {"public_key", Base64UrlEncode(Pub)}, {"tls_cert_sha256", Certs}, {"signature", Base64UrlEncode(Sig)}};
    }
} // namespace

TEST(JamServerAuth, SigningInputMatchesTheServer) {
    const std::vector<std::string> Certs{"aa", "bb"};
    EXPECT_EQ(JamServerAuth::SigningInput("ws", "eu-1", "SESSIONSESSIONSESSION1", "NONCE", Certs),
              "unrecorded-jam-server-auth-v1\nws\neu-1\nSESSIONSESSIONSESSION1\nNONCE\naa,bb");
    EXPECT_EQ(JamServerAuth::SigningInput("rest", "us-1", "", "N", {}), "unrecorded-jam-server-auth-v1\nrest\nus-1\n\nN\n");
    // Never a prefix of the client's hello input, and vice versa.
    EXPECT_FALSE(JamServerAuth::Prefix.starts_with("unrecorded-jam-v1"));
    EXPECT_FALSE(JamIdentity::HelloSigningInput(Session, Nonce, NodeKey).starts_with(JamServerAuth::Prefix));
}

TEST(JamServerAuth, AcceptsANodeSignedProofBoundToTheObservedCertificate) {
    Result<JamServerAuthResult> R = JamServerAuth::Verify(Pinned(), JamServerAuth::ContextWs, Session, Nonce, Cert, true, NodeProof());
    ASSERT_TRUE(R.has_value()) << R.error().Message;
    EXPECT_EQ(R->ServerId, "eu-1");
    EXPECT_EQ(R->PublicKey, NodeKey);
    EXPECT_TRUE(R->bChannelBound);
    EXPECT_TRUE(JamServerAuth::CertificateMatches(*R, Cert, true));
    EXPECT_FALSE(JamServerAuth::CertificateMatches(*R, OtherCert, true));
    EXPECT_TRUE(JamServerAuth::CertificateMatches(*R, "", false));
}

TEST(JamServerAuth, RefusesEveryMismatch) {
    const auto Check = [](const JamServerTrust& T, const std::string_view Ctx, const std::string_view Sess, const std::string_view N, const std::string_view Obs,
                          const bool bTls, const nlohmann::json& P) { return JamServerAuth::Verify(T, Ctx, Sess, N, Obs, bTls, P); };
    // Not pinned at all: nothing to verify against.
    EXPECT_FALSE(Check({}, "ws", Session, Nonce, Cert, true, NodeProof()));
    // A valid signature by a key we didn't pin is worthless.
    JamServerTrust WrongKey = Pinned();
    WrongKey.PinnedKeys = {"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"};
    Result<JamServerAuthResult> R = Check(WrongKey, "ws", Session, Nonce, Cert, true, NodeProof());
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::CryptoError);
    EXPECT_NE(R.error().Message.find("not pinned"), std::string::npos);
    // Another server's id, context, room or nonce (replay across them).
    EXPECT_FALSE(Check(Pinned("us-1"), "ws", Session, Nonce, Cert, true, NodeProof()));
    EXPECT_FALSE(Check(Pinned(), "rest", Session, Nonce, Cert, true, NodeProof()));
    EXPECT_FALSE(Check(Pinned(), "ws", "bbcdefghijklmnopqrstuv", Nonce, Cert, true, NodeProof()));
    EXPECT_FALSE(Check(Pinned(), "ws", Session, "42qtdL5idpX87vt6NxpvXvm_nNYLd5rHyY1y_tyKdkw", Cert, true, NodeProof()));
    // A tampered signature, server id or certificate list.
    nlohmann::json Bad = NodeProof();
    Bad["signature"] = std::string("i") + std::string(NodeSig).substr(1);
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, Cert, true, Bad));
    Bad = NodeProof();
    Bad["tls_cert_sha256"] = {Cert, OtherCert};
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, Cert, true, Bad));
    Bad = NodeProof();
    Bad["tls_cert_sha256"] = nlohmann::json::array();
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, Cert, true, Bad));
    // Channel binding: a relay's certificate isn't the one the key holder vouched for.
    R = Check(Pinned(), "ws", Session, Nonce, OtherCert, true, NodeProof());
    ASSERT_FALSE(R);
    EXPECT_NE(R.error().Message.find("TLS certificate"), std::string::npos);
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, "", true, NodeProof()));
    // Built-in servers must be reached over TLS.
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, "", false, NodeProof()));
    // Malformed proofs.
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, Cert, true, nlohmann::json::object()));
    Bad = NodeProof();
    Bad["tls_cert_sha256"] = {"ZZ"};
    EXPECT_FALSE(Check(Pinned(), "ws", Session, Nonce, Cert, true, Bad));
}

TEST(JamServerAuth, BindingRulesForCustomServers) {
    Ed25519::Seed Seed{};
    Seed.fill(9);
    const std::string Key = Base64UrlEncode(Ed25519::DerivePublicKey(Seed));
    const JamServerTrust Custom{.ServerId = {}, .PinnedKeys = {Key}, .bRequireChannelBinding = false};
    // Any server id is fine for a custom server (the pinned key is what identifies it).
    const nlohmann::json NoCerts = Sign(Seed, "rest", "my-jam", "", Nonce, {});
    Result<JamServerAuthResult> R = JamServerAuth::Verify(Custom, "rest", "", Nonce, Cert, true, NoCerts);
    ASSERT_TRUE(R.has_value()) << R.error().Message;
    EXPECT_FALSE(R->bChannelBound);
    EXPECT_TRUE(JamServerAuth::CertificateMatches(*R, OtherCert, true)); // nothing vouched: no cross-check possible
    // ...but the same unbound proof is refused where binding is required.
    JamServerTrust Strict = Custom;
    Strict.bRequireChannelBinding = true;
    EXPECT_FALSE(JamServerAuth::Verify(Strict, "rest", "", Nonce, Cert, true, NoCerts));
    // Plain ws on loopback (development): no certificate to bind to, accepted for custom servers.
    EXPECT_TRUE(JamServerAuth::Verify(Custom, "rest", "", Nonce, "", false, NoCerts).has_value());
    // When a custom server does list certificates, the observed one must be among them.
    const nlohmann::json Bound = Sign(Seed, "ws", "my-jam", Session, Nonce, {Cert});
    EXPECT_TRUE(JamServerAuth::Verify(Custom, "ws", Session, Nonce, Cert, true, Bound).has_value());
    EXPECT_FALSE(JamServerAuth::Verify(Custom, "ws", Session, Nonce, OtherCert, true, Bound).has_value());
}

TEST(JamServerAuth, NoncesAreFreshAndWellFormed) {
    Result<std::string> A = JamServerAuth::NewNonce();
    Result<std::string> B = JamServerAuth::NewNonce();
    ASSERT_TRUE(A && B);
    EXPECT_EQ(A->size(), 43u);
    EXPECT_NE(*A, *B);
    EXPECT_EQ(Base64UrlDecode(*A)->size(), 32u);
}

TEST(JamServerAuth, FingerprintMatchesTheServer) {
    EXPECT_EQ(JamServerAuth::Fingerprint(NodeKey), "fe81 2c12 f3ab 4ce6"); // keyFingerprint() in ServerIdentity.ts
    EXPECT_EQ(JamServerAuth::Fingerprint("not base64url!"), "");
}

TEST(JamServerAuth, ParsePinnedKeys) {
    EXPECT_TRUE(JamServerAuth::ParsePinnedKeys("")->empty());
    EXPECT_TRUE(JamServerAuth::ParsePinnedKeys("  , ")->empty());
    EXPECT_EQ(*JamServerAuth::ParsePinnedKeys(NodeKey), std::vector<std::string>{NodeKey});
    const std::string Two = std::string(NodeKey) + ", AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n";
    EXPECT_EQ(JamServerAuth::ParsePinnedKeys(Two)->size(), 2u);
    EXPECT_EQ(JamServerAuth::ParsePinnedKeys(std::string(NodeKey) + " " + NodeKey)->size(), 1u); // duplicates collapse
    EXPECT_FALSE(JamServerAuth::ParsePinnedKeys("short"));
    EXPECT_FALSE(JamServerAuth::ParsePinnedKeys(std::string(NodeKey) + "A"));
    EXPECT_FALSE(JamServerAuth::ParsePinnedKeys("6kpsY+KcUgq/9VB7Ey7F+ZVHdq6+vnuSQh7qaRRG0iw")); // standard base64, not base64url
    const std::string Three = std::string(NodeKey) + ",AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA,BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBA";
    EXPECT_FALSE(JamServerAuth::ParsePinnedKeys(Three));
}
