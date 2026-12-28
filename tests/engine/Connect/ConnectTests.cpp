// Unrecorded Connect (plan 10.10): the pure parts, no network. Crypto against RFC vectors and
// against the phone remote's own module (server/jam/web/connect/connect-crypto.js, vectors made
// with Node 26 on 2026-11-28), the pairing state machines (including a relay in the middle), the
// replay guard, presence timeouts and the authority rule, handoff timing, the QR encoder (checked
// by an independent decoder below), the group file, and the simulated player's handoff hooks.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "engine/Public/Connect/ConnectCrypto.h"
#include "engine/Public/Connect/ConnectDevices.h"
#include "engine/Public/Connect/ConnectGroupStore.h"
#include "engine/Public/Connect/ConnectHandoff.h"
#include "engine/Public/Connect/ConnectPairing.h"
#include "engine/Public/Connect/ConnectProtocol.h"
#include "engine/Public/Connect/QrCode.h"
#include "engine/Public/Connect/SimulatedConnectPlayer.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/X25519.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamProtocol.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    std::vector<std::uint8_t> FromHex(const std::string& Hex) {
        std::vector<std::uint8_t> Out;
        for (std::size_t I = 0; I + 1 < Hex.size(); I += 2) {
            Out.push_back(static_cast<std::uint8_t>(std::stoi(Hex.substr(I, 2), nullptr, 16)));
        }
        return Out;
    }

    std::array<std::uint8_t, 32> Key32(const std::string& Hex) {
        std::array<std::uint8_t, 32> Out{};
        const std::vector<std::uint8_t> B = FromHex(Hex);
        std::copy_n(B.begin(), 32, Out.begin());
        return Out;
    }

    std::array<std::uint8_t, 32> CountingSecret() {
        std::array<std::uint8_t, 32> S{};
        for (std::size_t I = 0; I < S.size(); ++I) {
            S[I] = static_cast<std::uint8_t>(I);
        }
        return S;
    }

    JamTrack Song(const std::string& Id, std::int64_t DurationMs = 200'000) {
        return JamTrack{.VideoId = Id, .Title = "Song " + Id, .Artist = "Artist", .Album = {}, .DurationMs = DurationMs, .ThumbnailUrl = {}};
    }

    double Steady() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
} // namespace

// --- Crypto ---

TEST(ConnectCrypto, X25519MatchesRfc7748) {
    // §5.2, first vector.
    const X25519::PublicKey Out = X25519::ScalarMult(Key32("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"),
                                                     Key32("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c"));
    EXPECT_EQ(Hash::ToHex(Out), "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    // §6.1 Diffie-Hellman.
    const X25519::PrivateKey Alice = Key32("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const X25519::PrivateKey Bob = Key32("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    EXPECT_EQ(Hash::ToHex(X25519::DerivePublicKey(Alice)), "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    EXPECT_EQ(Hash::ToHex(X25519::DerivePublicKey(Bob)), "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    Result<X25519::PublicKey> S1 = X25519::SharedSecret(Alice, X25519::DerivePublicKey(Bob));
    Result<X25519::PublicKey> S2 = X25519::SharedSecret(Bob, X25519::DerivePublicKey(Alice));
    ASSERT_TRUE(S1 && S2);
    EXPECT_EQ(Hash::ToHex(*S1), "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    EXPECT_EQ(*S1, *S2);
    // A low-order point (all zero) gives an all-zero secret: refused.
    EXPECT_FALSE(X25519::SharedSecret(Alice, X25519::PublicKey{}));
}

// Own-code exploit review 2026-11-28 (docs/SECURITY.md): the ways hand-written X25519 goes wrong.

TEST(ConnectCrypto, X25519PassesTheRfc7748SecondAndIteratedVectors) {
    // §5.2, second vector (its u has the top bit set: it must be masked, not reduced).
    EXPECT_EQ(Hash::ToHex(X25519::ScalarMult(Key32("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d"),
                                             Key32("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493"))),
              "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957");
    // §5.2 iterated: k = u = 9, then k, u = X25519(k, u), k. Catches carry and reduction slips that
    // single vectors miss (also checked against Node's OpenSSL X25519 on 2026-11-28).
    X25519::PrivateKey K{};
    K[0] = 9;
    X25519::PublicKey U{};
    U[0] = 9;
    for (int I = 1; I <= 1000; ++I) {
        const X25519::PublicKey R = X25519::ScalarMult(K, U);
        U = K;
        K = R;
        if (I == 1) {
            EXPECT_EQ(Hash::ToHex(K), "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079");
        }
    }
    EXPECT_EQ(Hash::ToHex(K), "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51");
}

TEST(ConnectCrypto, X25519ClampsTheScalarAndReadsUAsTheRfcSays) {
    const X25519::PrivateKey Alice = Key32("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const std::string Expected = "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a";
    // Clamping: the low 3 bits and bit 255 of the scalar don't matter, bit 254 is always set.
    X25519::PrivateKey Unclamped = Alice;
    Unclamped[0] = static_cast<std::uint8_t>(Unclamped[0] | 7);
    Unclamped[31] = static_cast<std::uint8_t>(Unclamped[31] | 0x80);
    EXPECT_EQ(Hash::ToHex(X25519::DerivePublicKey(Unclamped)), Expected);
    // u = p + 9 (a non-canonical 9) and 9 with the top bit set both act as 9.
    EXPECT_EQ(Hash::ToHex(X25519::ScalarMult(Alice, Key32("f6ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"))), Expected);
    EXPECT_EQ(Hash::ToHex(X25519::ScalarMult(Alice, Key32("0900000000000000000000000000000000000000000000000000000000000080"))), Expected);
}

TEST(ConnectCrypto, X25519RefusesEveryLowOrderPoint) {
    // The points of order 1, 2, 4 and 8 (libsodium's list, including the non-canonical p and p + 1)
    // and the same with the top bit set, which RFC 7748 masks off. Each makes the shared secret all
    // zero for a clamped scalar, which is how a man in the middle would force a known pairing key:
    // SharedSecret must refuse. (Node's OpenSSL X25519 refuses the same 14 inputs, 2026-11-28.)
    const char* LowOrder[] = {
        "0000000000000000000000000000000000000000000000000000000000000000", // 0
        "0100000000000000000000000000000000000000000000000000000000000000", // 1
        "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800", // order 8
        "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157", // order 8
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", // p - 1 (order 2)
        "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", // p (= 0)
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", // p + 1 (= 1)
        "0000000000000000000000000000000000000000000000000000000000000080", // the same, top bit set
        "0100000000000000000000000000000000000000000000000000000000000080",
        "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b880",
        "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f11d7",
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
        "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
    };
    Result<X25519::PrivateKey> Mine = X25519::GeneratePrivateKey();
    ASSERT_TRUE(Mine);
    for (const char* Hex : LowOrder) {
        EXPECT_FALSE(X25519::SharedSecret(*Mine, Key32(Hex))) << Hex;
        EXPECT_EQ(Hash::ToHex(X25519::ScalarMult(*Mine, Key32(Hex))), std::string(64, '0')) << Hex;
    }
    // And the pairing refuses one on either side, before any key is derived.
    ConnectInviterPairing Inviter("pairid-0123456789abcd");
    ConnectJoinerPairing Joiner;
    Result<std::string> Commitment = Joiner.Begin();
    ASSERT_TRUE(Commitment);
    ASSERT_TRUE(Inviter.OnRequest(*Commitment));
    EXPECT_FALSE(Joiner.OnKey("pairid-0123456789abcd", Base64UrlEncode(Key32(LowOrder[2])), ConnectPeerInfo{.Name = "Phone", .Type = ConnectDeviceType::Phone}));
    // A joiner that commits to a low-order key and reveals it honestly is refused by the inviter.
    ConnectInviterPairing Inviter2("pairid-0123456789abce");
    const std::vector<std::uint8_t> Nonce(16, 7);
    ASSERT_TRUE(Inviter2.OnRequest(ConnectCrypto::Commitment(Key32(LowOrder[3]), Nonce)));
    EXPECT_FALSE(Inviter2.OnReveal(Base64UrlEncode(Key32(LowOrder[3])), Base64UrlEncode(Nonce), nlohmann::json{{"n", "AAAAAAAAAAAAAAAA"}, {"c", "AAAAAAAAAAAAAAAAAAAAAA"}}));
}

TEST(ConnectCrypto, X25519TimeDoesNotDependOnTheScalar) {
    // The ladder is branch-free with masked swaps; a scalar of almost all zero bits and one of all
    // one bits must take the same time. Medians of interleaved runs, so a busy machine slows both.
    X25519::PrivateKey Sparse{};
    X25519::PrivateKey Dense{};
    Dense.fill(0xff);
    const X25519::PublicKey U = Key32("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c");
    std::vector<double> TSparse;
    std::vector<double> TDense;
    volatile std::uint8_t Sink = 0;
    for (int I = 0; I < 61; ++I) {
        for (int Which = 0; Which < 2; ++Which) {
            const auto T0 = std::chrono::steady_clock::now();
            const X25519::PublicKey R = X25519::ScalarMult(Which == 0 ? Sparse : Dense, U);
            const auto T1 = std::chrono::steady_clock::now();
            Sink = static_cast<std::uint8_t>(Sink ^ R[0]);
            (Which == 0 ? TSparse : TDense).push_back(std::chrono::duration<double, std::micro>(T1 - T0).count());
        }
    }
    std::ranges::sort(TSparse);
    std::ranges::sort(TDense);
    const double Ratio = TSparse[TSparse.size() / 2] / TDense[TDense.size() / 2];
    EXPECT_GT(Ratio, 0.8) << "sparse " << TSparse[30] << " us, dense " << TDense[30] << " us";
    EXPECT_LT(Ratio, 1.25) << "sparse " << TSparse[30] << " us, dense " << TDense[30] << " us";
}

TEST(ConnectCrypto, HkdfMatchesRfc5869) {
    const std::vector<std::uint8_t> Ikm(22, 0x0b);
    const std::vector<std::uint8_t> Salt = FromHex("000102030405060708090a0b0c");
    const std::vector<std::uint8_t> InfoBytes = FromHex("f0f1f2f3f4f5f6f7f8f9");
    const std::string Info(InfoBytes.begin(), InfoBytes.end());
    Result<std::vector<std::uint8_t>> Okm = Hash::HkdfSha256(Ikm, Salt, Info, 42);
    ASSERT_TRUE(Okm);
    EXPECT_EQ(Hash::ToHex(*Okm), "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");
    EXPECT_FALSE(Hash::HkdfSha256(Ikm, Salt, Info, 0));
    // Test case 3: no salt and no info, the path DeriveGroup takes (an empty salt means HashLen
    // zero bytes, RFC 5869 §2.2).
    Result<std::vector<std::uint8_t>> Okm3 = Hash::HkdfSha256(Ikm, {}, "", 42);
    ASSERT_TRUE(Okm3);
    EXPECT_EQ(Hash::ToHex(*Okm3), "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8");
    // The output length limit (255 blocks) holds at the edge.
    EXPECT_TRUE(Hash::HkdfSha256(Ikm, {}, "", 255 * 32));
    EXPECT_FALSE(Hash::HkdfSha256(Ikm, {}, "", 255 * 32 + 1));
}

TEST(ConnectCrypto, AgreesWithThePhoneRemotesCrypto) {
    const std::array<std::uint8_t, 32> Secret = CountingSecret();
    Result<ConnectGroupKeys> G = ConnectCrypto::DeriveGroup(Secret);
    ASSERT_TRUE(G);
    EXPECT_EQ(G->Token, "9WNM5WB1cFsAyBPBIpewxF4ll77wv9PmhuhEcR3oMyM");
    EXPECT_EQ(G->GroupId, "WNyh-VAA3VjH_9drs8tX5w");
    EXPECT_EQ(Hash::ToHex(G->BoxKey), "b26936317565f068db0228a5e9f0176698aa6758f1f0d7a70761a348fd78dfe7");
    EXPECT_EQ(ConnectCrypto::DeviceIdFor(G->GroupId, "11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"), "nrHKmfK9EyFJViNkm8fN-Q");

    std::array<std::uint8_t, 16> Nonce{};
    for (std::size_t I = 0; I < Nonce.size(); ++I) {
        Nonce[I] = static_cast<std::uint8_t>(0xA0 + I);
    }
    const X25519::PublicKey AlicePub = Key32("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    const X25519::PublicKey BobPub = Key32("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    EXPECT_EQ(ConnectCrypto::Commitment(BobPub, Nonce), "JIaOTFwY3OIrjiPrTPpFWWOerV_W85UZ-BQ9PER5FWw");
    Result<ConnectPairSecrets> P =
        ConnectCrypto::PairSecrets(Key32("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"), "pairpairpairpairpairpa", AlicePub, BobPub, Nonce);
    ASSERT_TRUE(P);
    EXPECT_EQ(Hash::ToHex(P->Key), "6e824c0621591ceccd9f90900871f8fe3b59d84d77e0116cf18c8a6c035ef645");
    EXPECT_EQ(P->Sas, "258361");

    // A box sealed by WebCrypto opens here, and only with its exact AAD.
    const nlohmann::json Box = {{"n", "AQIDBAUGBwgJCgsM"}, {"c", "JrvpOtHGXrpicYQX-ujAo0fC0JeKMTN-FvYPoqTp86uHYM4"}};
    Result<std::string> Plain = ConnectCrypto::Open(G->BoxKey, ConnectCrypto::BoxAad(G->GroupId, "AAAAAAAAAAAAAAAAAAAAAA", ""), Box);
    ASSERT_TRUE(Plain);
    EXPECT_EQ(*Plain, R"({"hello":"connect"})");
    EXPECT_FALSE(ConnectCrypto::Open(G->BoxKey, ConnectCrypto::BoxAad(G->GroupId, "AAAAAAAAAAAAAAAAAAAAAA", "BBBBBBBBBBBBBBBBBBBBBB"), Box));
    EXPECT_FALSE(ConnectCrypto::Open(G->BoxKey, ConnectCrypto::BoxAad(G->GroupId, "BBBBBBBBBBBBBBBBBBBBBB", ""), Box));
}

TEST(ConnectCrypto, SealedBoxesAreBoundToSenderAndRecipient) {
    Result<ConnectGroupKeys> G = ConnectCrypto::DeriveGroup(CountingSecret());
    ASSERT_TRUE(G);
    const std::string Aad = ConnectCrypto::BoxAad(G->GroupId, "from", "to");
    Result<nlohmann::json> Box = ConnectCrypto::Seal(G->BoxKey, Aad, "secret words");
    ASSERT_TRUE(Box);
    EXPECT_EQ(ConnectCrypto::Open(G->BoxKey, Aad, *Box).value_or(""), "secret words");
    EXPECT_FALSE(ConnectCrypto::Open(G->BoxKey, ConnectCrypto::BoxAad(G->GroupId, "from", ""), *Box)) << "not as a broadcast";
    nlohmann::json Tampered = *Box;
    std::string C = Tampered["c"].get<std::string>();
    C[3] = C[3] == 'A' ? 'B' : 'A';
    Tampered["c"] = C;
    EXPECT_FALSE(ConnectCrypto::Open(G->BoxKey, Aad, Tampered));
    // Another group's key never opens it.
    std::array<std::uint8_t, 32> Other = CountingSecret();
    Other[0] = 99;
    Result<ConnectGroupKeys> G2 = ConnectCrypto::DeriveGroup(Other);
    ASSERT_TRUE(G2);
    EXPECT_FALSE(ConnectCrypto::Open(G2->BoxKey, Aad, *Box));
}

TEST(ConnectCrypto, CodesAreReadForgivingly) {
    EXPECT_EQ(ConnectCrypto::NormaliseCode("abcd-efgh").value_or(""), "ABCDEFGH");
    EXPECT_EQ(ConnectCrypto::NormaliseCode(" 0OIL 1234 ").value_or(""), "00111234");
    EXPECT_FALSE(ConnectCrypto::NormaliseCode("ABCU1234")) << "U is not in the alphabet";
    EXPECT_FALSE(ConnectCrypto::NormaliseCode("ABC123"));
    EXPECT_FALSE(ConnectCrypto::NormaliseCode("ABCD12345"));
    EXPECT_EQ(ConnectCrypto::FormatCode("ABCD1234"), "ABCD-1234");
}

TEST(ConnectCrypto, HelloSignatureIsDomainSeparatedFromTheJams) {
    const JamIdentity Id = JamIdentity::FromSeed(Ed25519::Seed{});
    EXPECT_EQ(JamIdentity::ConnectHelloSigningInput("NONCE", "KEY"), "unrecorded-connect-v1\nhello\nNONCE\nKEY");
    EXPECT_NE(Id.SignConnectHello("NONCE"), Id.SignHello("", "NONCE"));
    EXPECT_EQ(Id.SignConnectHello("NONCE").size(), 86u);
}

// --- Pairing ---

TEST(ConnectPairing, BothSidesAgreeAndTheSecretArrives) {
    ConnectJoinerPairing Joiner;
    Result<std::string> Commitment = Joiner.Begin();
    ASSERT_TRUE(Commitment);
    ConnectInviterPairing Inviter("pairpairpairpairpairpa");
    Result<std::string> InviterKey = Inviter.OnRequest(*Commitment);
    ASSERT_TRUE(InviterKey);
    Result<ConnectJoinerPairing::Reveal> Reveal = Joiner.OnKey("pairpairpairpairpairpa", *InviterKey, {.Name = "Pixel", .Type = ConnectDeviceType::Phone});
    ASSERT_TRUE(Reveal);
    Result<ConnectPeerInfo> Peer = Inviter.OnReveal(Reveal->PublicKey, Reveal->Nonce, Reveal->Info);
    ASSERT_TRUE(Peer) << Peer.error().Message;
    EXPECT_EQ(Peer->Name, "Pixel");
    EXPECT_EQ(Peer->Type, ConnectDeviceType::Phone);
    EXPECT_EQ(Inviter.GetSas(), Joiner.GetSas());
    EXPECT_EQ(Inviter.GetSas().size(), 6u);
    const std::array<std::uint8_t, 32> Secret = CountingSecret();
    Result<nlohmann::json> Grant = Inviter.Grant(Secret, "Desk");
    ASSERT_TRUE(Grant);
    Result<ConnectJoinerPairing::Grant> Got = Joiner.OnGranted(*Grant);
    ASSERT_TRUE(Got);
    EXPECT_EQ(Got->Secret, Secret);
    EXPECT_EQ(Got->InviterName, "Desk");
    // Nothing can be granted twice.
    EXPECT_FALSE(Inviter.Grant(Secret, "Desk"));
    EXPECT_FALSE(Joiner.OnGranted(*Grant));
}

TEST(ConnectPairing, ARelayInTheMiddleIsCaught) {
    // Mallory (the server, or someone who saw the code) swaps keys both ways.
    ConnectJoinerPairing Joiner;
    Result<std::string> Commitment = Joiner.Begin();
    ASSERT_TRUE(Commitment);
    ConnectInviterPairing Inviter("pairpairpairpairpairpa");
    Result<std::string> InviterKey = Inviter.OnRequest(*Commitment);
    ASSERT_TRUE(InviterKey);
    ConnectInviterPairing MalloryAsInviter("pairpairpairpairpairpa");
    Result<std::string> MalloryKey = MalloryAsInviter.OnRequest(*Commitment);
    ASSERT_TRUE(MalloryKey);
    Result<ConnectJoinerPairing::Reveal> Reveal = Joiner.OnKey("pairpairpairpairpairpa", *MalloryKey, {.Name = "Phone", .Type = ConnectDeviceType::Phone});
    ASSERT_TRUE(Reveal);
    // Mallory must reveal a key to the inviter that matches the joiner's commitment: only the joiner's own does.
    ConnectJoinerPairing MalloryAsJoiner;
    ASSERT_TRUE(MalloryAsJoiner.Begin());
    Result<ConnectJoinerPairing::Reveal> Fake = MalloryAsJoiner.OnKey("pairpairpairpairpairpa", *InviterKey, {.Name = "Phone", .Type = ConnectDeviceType::Phone});
    ASSERT_TRUE(Fake);
    Result<ConnectPeerInfo> Refused = Inviter.OnReveal(Fake->PublicKey, Fake->Nonce, Fake->Info);
    EXPECT_FALSE(Refused) << "a key other than the committed one is refused";
    EXPECT_EQ(Inviter.GetStage(), ConnectInviterPairing::Stage::Failed);
    // Forwarding the joiner's real reveal instead: the inviter derives a key with Mallory's swap
    // missing, so the info box doesn't open (or the check codes differ).
    ConnectInviterPairing Inviter2("pairpairpairpairpairpa");
    ASSERT_TRUE(Inviter2.OnRequest(*Commitment));
    Result<ConnectPeerInfo> Forwarded = Inviter2.OnReveal(Reveal->PublicKey, Reveal->Nonce, Reveal->Info);
    EXPECT_TRUE(!Forwarded || Inviter2.GetSas() != Joiner.GetSas());
}

TEST(ConnectPairing, StepsOutOfOrderAreRefused) {
    ConnectInviterPairing Inviter("pairpairpairpairpairpa");
    EXPECT_FALSE(Inviter.OnReveal("x", "y", nlohmann::json::object()));
    EXPECT_FALSE(Inviter.Grant(CountingSecret(), "Desk"));
    ConnectJoinerPairing Joiner;
    EXPECT_FALSE(Joiner.OnGranted(nlohmann::json::object()));
    EXPECT_FALSE(ParseX25519Key("short"));
}

// --- Replay guard ---

TEST(ConnectReplay, CountersBootsAndClock) {
    ConnectReplayGuard G;
    EXPECT_TRUE(G.Accept("a", "boot1", 1, 1000, 1000));
    EXPECT_FALSE(G.Accept("a", "boot1", 1, 1000, 1000)) << "same counter";
    EXPECT_TRUE(G.Accept("a", "boot1", 2, 1000, 1000));
    EXPECT_TRUE(G.Accept("b", "boot9", 1, 1000, 1000)) << "per sender";
    EXPECT_TRUE(G.Accept("a", "boot2", 1, 1000, 1000)) << "a restart starts over";
    EXPECT_FALSE(G.Accept("a", "boot1", 3, 1000, 1000)) << "an old boot is a replay";
    EXPECT_FALSE(G.Accept("a", "boot2", 5, 100'000, 1000)) << "too far from our clock";
}

TEST(ConnectReplay, AForgedOfflineDoesNotReopenReplays) {
    // Own-code exploit review 2026-11-28: the client used to forget a sender on device_offline, which
    // the server sends. A hostile relay could say "a went offline" and then deliver a's commands of
    // the last minute a second time. Now only silence past the clock window forgets.
    ConnectReplayGuard G;
    ASSERT_TRUE(G.Accept("a", "boot1", 7, 10'000, 10'000));
    G.Prune(11'000); // what device_offline does now
    EXPECT_FALSE(G.Accept("a", "boot1", 7, 10'000, 11'000)) << "replayed after a (forged) offline";
    EXPECT_TRUE(G.Accept("a", "boot1", 8, 11'000, 11'000)) << "the real next message still passes";
    // Silent for longer than ForgetAfterMs: forgotten, and every old message is stale by then.
    G.Prune(11'000 + ConnectReplayGuard::ForgetAfterMs + 1);
    EXPECT_EQ(G.Size(), 0u);
    EXPECT_FALSE(G.Accept("a", "boot1", 8, 11'000, 11'000 + ConnectReplayGuard::ForgetAfterMs + 1)) << "stale";
}

// --- Devices and authority ---

TEST(ConnectDevices, PresenceTimesOutAndOfflineRemovesAtOnce) {
    ConnectDeviceTable T;
    ConnectPresence P;
    P.Name = "Laptop";
    T.OnOnline("b", 0.0);
    EXPECT_TRUE(T.OnPresence("b", P, 100.0));
    EXPECT_FALSE(T.OnPresence("b", P, 200.0)) << "nothing changed";
    T.OnPresence("c", P, 100.0);
    EXPECT_TRUE(T.Expire(100.0 + ConnectDeviceTable::PresenceTimeoutMs - 1).empty());
    T.OnPresence("b", P, 14'000.0);
    const std::vector<std::string> Gone = T.Expire(100.0 + ConnectDeviceTable::PresenceTimeoutMs + 1);
    ASSERT_EQ(Gone.size(), 1u);
    EXPECT_EQ(Gone[0], "c");
    EXPECT_TRUE(T.OnOffline("b"));
    EXPECT_EQ(T.GetAll().size(), 0u);
}

TEST(ConnectDevices, TheHighestClaimPlays) {
    ConnectDeviceTable T;
    ConnectPresence P;
    P.bActive = true;
    P.Epoch = 4;
    T.OnPresence("bbb", P, 0.0);
    EXPECT_EQ(T.Resolve("self", false, 0).DeviceId, "bbb");
    EXPECT_EQ(T.Resolve("self", true, 5).DeviceId, "self") << "a newer claim wins";
    EXPECT_EQ(T.Resolve("aaa", true, 4).DeviceId, "bbb") << "a tie goes to the higher id";
    EXPECT_EQ(T.Resolve("zzz", true, 4).DeviceId, "zzz");
    EXPECT_EQ(T.MaxEpoch(), 4u);
    // A remote that can't play never holds it, whatever it claims.
    ConnectPresence Phone;
    Phone.bActive = true;
    Phone.Epoch = 99;
    Phone.bCanPlay = false;
    T.OnPresence("phone", Phone, 0.0);
    EXPECT_EQ(T.Resolve("self", false, 0).DeviceId, "bbb");
    T.Clear();
    EXPECT_EQ(T.Resolve("self", false, 0).DeviceId, "") << "nobody plays";
}

// --- Handoff timing ---

TEST(ConnectHandoff, CommitLeavesRoomAndCarriesThePosition) {
    const ConnectHandoff::CommitPlan P = ConnectHandoff::PlanCommit(10'000, 61'000, true, 350, 40.0, 200'000);
    EXPECT_EQ(P.StartAtServerMs, 10'000 + 350 + 40);
    EXPECT_EQ(P.PosMs, 61'000 + 390) << "where the sender will be at the switch";
    const ConnectHandoff::CommitPlan Paused = ConnectHandoff::PlanCommit(10'000, 61'000, false, 0, 0.0, 200'000);
    EXPECT_EQ(Paused.StartAtServerMs, 10'000 + ConnectHandoff::MinLeadMs);
    EXPECT_EQ(Paused.PosMs, 61'000) << "a paused transfer keeps the position";
    EXPECT_EQ(ConnectHandoff::PlanCommit(0, 0, true, 99'999, 0.0, 0).StartAtServerMs, ConnectHandoff::MaxLeadMs);
    EXPECT_EQ(ConnectHandoff::PlanCommit(0, 199'900, true, 350, 0.0, 200'000).PosMs, 199'999) << "never past the end";
}

TEST(ConnectHandoff, TargetWaitsOrCatchesUp) {
    const ConnectHandoff::StartPlan Early = ConnectHandoff::PlanStart(10'000, 5'000, true, 9'750);
    EXPECT_DOUBLE_EQ(Early.WaitMs, 250.0);
    EXPECT_EQ(Early.PosMs, 5'000);
    const ConnectHandoff::StartPlan Late = ConnectHandoff::PlanStart(10'000, 5'000, true, 10'120);
    EXPECT_DOUBLE_EQ(Late.WaitMs, 0.0);
    EXPECT_EQ(Late.PosMs, 5'120) << "late by 120 ms: start 120 ms further in";
    EXPECT_EQ(ConnectHandoff::PlanStart(10'000, 5'000, false, 10'500).PosMs, 5'000);
}

TEST(ConnectHandoff, FadeIsEqualPowerAndEnds) {
    EXPECT_FLOAT_EQ(ConnectHandoff::FadeGain(0.0, 400), 1.0f);
    EXPECT_NEAR(ConnectHandoff::FadeGain(200.0, 400), 0.7071f, 1e-3);
    EXPECT_FLOAT_EQ(ConnectHandoff::FadeGain(400.0, 400), 0.0f);
    EXPECT_FLOAT_EQ(ConnectHandoff::FadeGain(10.0, 0), 0.0f);
}

// --- Protocol ---

TEST(ConnectProtocolTests, PresenceAndCommandsRoundTripAndValidate) {
    ConnectPresence P;
    P.Name = std::string(80, 'x'); // cut to 64
    P.bActive = true;
    P.Epoch = 7;
    P.State = ConnectPlayState::Playing;
    P.Now = Song("dQw4w9WgXcQ");
    P.Now->ThumbnailUrl = "https://evil.example/x.jpg"; // not an allowlisted host: dropped
    P.PosMs = 1234;
    P.AtServerMs = 99;
    P.Repeat = ConnectRepeat::One;
    const nlohmann::json J = ConnectProtocol::EncodePresence(P);
    ASSERT_TRUE(ConnectProtocol::ValidateE2eBody("presence", J));
    EXPECT_FALSE(J["now"].contains("thumbnail_url"));
    const ConnectPresence Back = ConnectProtocol::DecodePresence(J);
    EXPECT_EQ(Back.Name.size(), 64u);
    EXPECT_EQ(Back.Epoch, 7u);
    EXPECT_EQ(Back.Repeat, ConnectRepeat::One);
    EXPECT_EQ(Back.Now->VideoId, "dQw4w9WgXcQ");

    ConnectCommand C;
    C.Action = "play_here";
    C.Tracks = {Song("dQw4w9WgXcQ"), Song("9bZkp7q19f0")};
    C.Index = 1;
    C.Context = ConnectQueueContext{.Kind = "playlist", .Id = "PL123", .Title = "Mix", .Radio = {}};
    const nlohmann::json CJ = ConnectProtocol::EncodeCommand("c1", C);
    ASSERT_TRUE(ConnectProtocol::ValidateE2eBody("command", CJ));
    const ConnectCommand CB = ConnectProtocol::DecodeCommand(CJ);
    EXPECT_EQ(CB.Tracks.size(), 2u);
    EXPECT_EQ(CB.Index, 1);
    EXPECT_EQ(CB.Context->Id, "PL123");

    // Plaintexts are checked like server frames.
    EXPECT_TRUE(ConnectProtocol::ParseE2ePlaintext(ConnectCrypto::Envelope("AAAAAAAAAAA", 1, 5, "presence", J)));
    EXPECT_FALSE(ConnectProtocol::ParseE2ePlaintext(ConnectCrypto::Envelope("AAAAAAAAAAA", 1, 5, "presence", nlohmann::json{{"name", "x"}})));
    EXPECT_FALSE(ConnectProtocol::ParseE2ePlaintext(ConnectCrypto::Envelope("AAAAAAAAAAA", 1, 5, "nonsense", nlohmann::json::object())));
    EXPECT_FALSE(ConnectProtocol::ParseE2ePlaintext("not json"));
}

TEST(ConnectProtocolTests, ServerFramesAreValidatedByType) {
    EXPECT_TRUE(ConnectProtocol::ParseServerFrame(R"({"type":"device_online","seq":0,"ts":1,"payload":{"device_id":"AAAAAAAAAAAAAAAAAAAAAA"}})"));
    EXPECT_FALSE(ConnectProtocol::ParseServerFrame(R"({"type":"device_online","seq":0,"ts":1,"payload":{"device_id":"short"}})"));
    Result<ConnectServerFrame> Unknown = ConnectProtocol::ParseServerFrame(R"({"type":"state_delta","seq":0,"ts":1,"payload":{}})");
    ASSERT_FALSE(Unknown);
    EXPECT_EQ(Unknown.error().Code, ErrorCode::NotFound) << "a Jam event on the Connect socket is unknown here";
    EXPECT_TRUE(ConnectProtocol::BuildClientFrame("pair_start", nlohmann::json::object(), 1, 1));
    EXPECT_FALSE(ConnectProtocol::BuildClientFrame("pair_start", {{"x", 1}}, 1, 1));
    EXPECT_FALSE(ConnectProtocol::BuildClientFrame("chat", {{"text", "hi"}}, 1, 1)) << "a Jam command isn't a Connect one";
}

// --- QR code, with an independent decoder ---

namespace {
    /** Decodes a level-M, byte-mode symbol; empty on any failure (format, ECC, mode). */
    std::string DecodeQr(const QrCode& Q) {
        const int Size = Q.GetSize();
        const int Version = (Size - 17) / 4;
        // Format bits, first copy (around the top-left finder).
        int Bits = 0;
        for (int I = 0; I <= 5; ++I) Bits |= (Q.IsDark(8, I) ? 1 : 0) << I;
        Bits |= (Q.IsDark(8, 7) ? 1 : 0) << 6;
        Bits |= (Q.IsDark(8, 8) ? 1 : 0) << 7;
        Bits |= (Q.IsDark(7, 8) ? 1 : 0) << 8;
        for (int I = 9; I < 15; ++I) Bits |= (Q.IsDark(14 - I, 8) ? 1 : 0) << I;
        int Mask = -1;
        for (int Candidate = 0; Candidate < 8; ++Candidate) {
            int Rem = Candidate; // level M = 00
            for (int I = 0; I < 10; ++I) Rem = (Rem << 1) ^ ((Rem >> 9) * 0x537);
            if ((((Candidate << 10) | Rem) ^ 0x5412) == Bits) Mask = Candidate;
        }
        if (Mask < 0) return {};
        const std::vector<std::vector<bool>> Function = QrCode::FunctionMap(Version);
        std::vector<std::uint8_t> Codewords(static_cast<std::size_t>(QrCode::TotalCodewords(Version)), 0);
        std::size_t BitIndex = 0;
        for (int Right = Size - 1; Right >= 1; Right -= 2) {
            if (Right == 6) Right = 5;
            for (int Vert = 0; Vert < Size; ++Vert) {
                for (int J = 0; J < 2; ++J) {
                    const int X = Right - J;
                    const int Y = ((Right + 1) & 2) == 0 ? Size - 1 - Vert : Vert;
                    if (Function[Y][X] || BitIndex >= Codewords.size() * 8) continue;
                    if (Q.IsDark(X, Y) != QrCode::MaskBit(Mask, X, Y)) Codewords[BitIndex >> 3] |= static_cast<std::uint8_t>(1 << (7 - (BitIndex & 7)));
                    ++BitIndex;
                }
            }
        }
        // De-interleave and check every block.
        const int Blocks = QrCode::BlockCount(Version);
        const int Ecc = QrCode::EccPerBlock(Version);
        const int Raw = QrCode::TotalCodewords(Version);
        const int NumShort = Blocks - Raw % Blocks;
        const int ShortData = Raw / Blocks - Ecc;
        std::vector<std::vector<std::uint8_t>> Data(static_cast<std::size_t>(Blocks)), Checks(static_cast<std::size_t>(Blocks));
        std::size_t K = 0;
        for (int I = 0; I < ShortData + 1; ++I) {
            for (int B = 0; B < Blocks; ++B) {
                if (I < ShortData || B >= NumShort) Data[static_cast<std::size_t>(B)].push_back(Codewords[K++]);
            }
        }
        for (int I = 0; I < Ecc; ++I) {
            for (int B = 0; B < Blocks; ++B) Checks[static_cast<std::size_t>(B)].push_back(Codewords[K++]);
        }
        std::vector<std::uint8_t> All;
        for (int B = 0; B < Blocks; ++B) {
            if (QrCode::ReedSolomon(Data[static_cast<std::size_t>(B)], Ecc) != Checks[static_cast<std::size_t>(B)]) return {};
            All.insert(All.end(), Data[static_cast<std::size_t>(B)].begin(), Data[static_cast<std::size_t>(B)].end());
        }
        const auto Read = [&All](std::size_t& Pos, const int N) {
            int V = 0;
            for (int I = 0; I < N; ++I, ++Pos) V = (V << 1) | ((All[Pos >> 3] >> (7 - (Pos & 7))) & 1);
            return V;
        };
        std::size_t Pos = 0;
        if (Read(Pos, 4) != 4) return {};
        const int Len = Read(Pos, Version < 10 ? 8 : 16);
        std::string Out;
        for (int I = 0; I < Len; ++I) Out += static_cast<char>(Read(Pos, 8));
        return Out;
    }
} // namespace

TEST(ConnectQr, EncodesThePairingLinkAndDecodesBack) {
    const std::string Link = "https://52.19.60.1/connect/#pair=ABCD1234";
    Result<QrCode> Q = QrCode::Encode(Link);
    ASSERT_TRUE(Q);
    EXPECT_EQ(Q->GetSize(), 17 + 4 * Q->GetVersion());
    EXPECT_LE(Q->GetVersion(), 4);
    EXPECT_EQ(DecodeQr(*Q), Link);
    // Finder pattern corners are dark, the separator light.
    EXPECT_TRUE(Q->IsDark(0, 0));
    EXPECT_FALSE(Q->IsDark(7, 0));
    // Every version up to 10 (alignment patterns, version blocks, several ECC blocks).
    for (const std::size_t Len : {1u, 14u, 60u, 100u, 150u, 200u}) {
        const std::string Text(Len, 'k');
        Result<QrCode> R = QrCode::Encode(Text);
        ASSERT_TRUE(R) << Len;
        EXPECT_EQ(DecodeQr(*R), Text) << "version " << R->GetVersion();
    }
    EXPECT_FALSE(QrCode::Encode(std::string(300, 'k')));
}

// --- Group file ---

TEST(ConnectGroupStoreTests, RoundTripsUnderDpapiAndForgets) {
    const std::filesystem::path Dir = Testing::TestTempDir("ytm-connect-store-" + std::to_string(std::rand()));
    const std::filesystem::path File = Dir / "connect-group.bin";
    Result<std::optional<ConnectGroupRecord>> None = ConnectGroupStore::Load(File);
    ASSERT_TRUE(None);
    EXPECT_FALSE(None->has_value());
    ConnectGroupRecord R;
    R.Secret = CountingSecret();
    R.ServerUrl = "http://127.0.0.1:1234";
    ASSERT_TRUE(ConnectGroupStore::Save(File, R));
    // Not plaintext on disk.
    std::ifstream In(File, std::ios::binary);
    const std::string Raw((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    In.close();
    EXPECT_EQ(Raw.find("127.0.0.1"), std::string::npos);
    Result<std::optional<ConnectGroupRecord>> Back = ConnectGroupStore::Load(File);
    ASSERT_TRUE(Back && Back->has_value());
    EXPECT_EQ((*Back)->Secret, R.Secret);
    EXPECT_EQ((*Back)->ServerUrl, R.ServerUrl);
    ASSERT_TRUE(ConnectGroupStore::Remove(File));
    EXPECT_FALSE(std::filesystem::exists(File));
    std::filesystem::remove_all(Dir);
}

// --- The simulated player's handoff hooks ---

TEST(SimulatedConnectPlayerTests, PrepareLoadsPausedThenPlaysFromThere) {
    SimulatedConnectPlayer P(30.0);
    P.PrepareTransfer({Song("dQw4w9WgXcQ"), Song("9bZkp7q19f0")}, 42'000, true, ConnectRepeat::All, {});
    EXPECT_EQ(P.GetLocalState().State, ConnectPlayState::Loading);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    ConnectLocalState L = P.GetLocalState();
    EXPECT_EQ(L.State, ConnectPlayState::Paused) << "pre-resolved, not playing yet";
    EXPECT_EQ(L.PositionMs, 42'000);
    EXPECT_TRUE(L.bShuffle);
    const double Before = Steady();
    P.Play();
    EXPECT_GE(P.GetLastStartLocalMs(), Before);
    P.SetFadeGain(0.5f);
    EXPECT_GT(P.GetFadeStartLocalMs(), 0.0);
    P.StopAfterHandoff();
    EXPECT_EQ(P.GetLocalState().State, ConnectPlayState::Paused);
    EXPECT_FLOAT_EQ(P.GetFadeGain(), 1.0f) << "the gain is restored for the next play";
    int Index = -1;
    int Total = 0;
    const std::vector<ConnectQueueEntry> Q = P.GetQueueFromCurrent(100, Index, Total);
    ASSERT_EQ(Q.size(), 2u);
    EXPECT_TRUE(P.QueueRemove(Q[1].Id));
    EXPECT_FALSE(P.QueueRemove(Q[0].Id)) << "never the current item";
}
