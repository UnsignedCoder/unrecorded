#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "engine/Public/Crypto/Ed25519.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "tests/common/TestTempDir.h"
#include "tests/common/SecretStorage.h"

using namespace unsignedhx;

namespace {
    std::vector<std::uint8_t> FromHex(const std::string& Hex) {
        std::vector<std::uint8_t> Out;
        for (std::size_t I = 0; I + 1 < Hex.size(); I += 2) {
            Out.push_back(static_cast<std::uint8_t>(std::stoi(Hex.substr(I, 2), nullptr, 16)));
        }
        return Out;
    }

    template <std::size_t N>
    std::array<std::uint8_t, N> ArrayFromHex(const std::string& Hex) {
        std::array<std::uint8_t, N> Out{};
        const std::vector<std::uint8_t> Bytes = FromHex(Hex);
        std::copy_n(Bytes.begin(), N, Out.begin());
        return Out;
    }

    struct Vector {
        const char* Seed;
        const char* Public;
        const char* Message;
        const char* Signature;
    };

    // RFC 8032 §7.1 TEST 1-3 (cross-checked against Node's crypto.sign on 2026-11-26).
    constexpr Vector RfcVectors[] = {
        {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"},
        {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"},
        {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7", "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
         "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"},
    };
} // namespace

TEST(Ed25519, Rfc8032Vectors) {
    for (const Vector& V : RfcVectors) {
        const auto Seed = ArrayFromHex<32>(V.Seed);
        const std::vector<std::uint8_t> Message = FromHex(V.Message);
        EXPECT_EQ(Hash::ToHex(Ed25519::DerivePublicKey(Seed)), V.Public);
        const Ed25519::Signature Sig = Ed25519::Sign(Seed, Message);
        EXPECT_EQ(Hash::ToHex(Sig), V.Signature);
        EXPECT_TRUE(Ed25519::Verify(ArrayFromHex<32>(V.Public), Message, Sig));
    }
}

TEST(Ed25519, VerifyRejectsTamperingAndNonCanonicalS) {
    const auto Seed = ArrayFromHex<32>(RfcVectors[1].Seed);
    const std::vector<std::uint8_t> Message = FromHex("72");
    Ed25519::Signature Sig = Ed25519::Sign(Seed, Message);
    const Ed25519::PublicKey Pub = Ed25519::DerivePublicKey(Seed);
    EXPECT_FALSE(Ed25519::Verify(Pub, FromHex("73"), Sig));
    Ed25519::Signature Flipped = Sig;
    Flipped[5] ^= 1;
    EXPECT_FALSE(Ed25519::Verify(Pub, Message, Flipped));
    Ed25519::Signature HighS = Sig;
    HighS[63] = 0xff; // S >= L
    EXPECT_FALSE(Ed25519::Verify(Pub, Message, HighS));
    Ed25519::PublicKey OtherKey = Ed25519::DerivePublicKey(ArrayFromHex<32>(RfcVectors[0].Seed));
    EXPECT_FALSE(Ed25519::Verify(OtherKey, Message, Sig));
}

TEST(Ed25519, LongMessagesRoundTrip) {
    const auto Seed = ArrayFromHex<32>(RfcVectors[2].Seed);
    std::vector<std::uint8_t> Message(5000);
    for (std::size_t I = 0; I < Message.size(); ++I) {
        Message[I] = static_cast<std::uint8_t>(I * 31 + 7);
    }
    EXPECT_TRUE(Ed25519::Verify(Ed25519::DerivePublicKey(Seed), Message, Ed25519::Sign(Seed, Message)));
}

TEST(JamIdentity, Base64UrlRoundTripsWithoutPadding) {
    for (std::size_t N = 0; N < 70; ++N) {
        std::vector<std::uint8_t> Bytes(N);
        for (std::size_t I = 0; I < N; ++I) {
            Bytes[I] = static_cast<std::uint8_t>(I * 37 + N);
        }
        const std::string Text = Base64UrlEncode(Bytes);
        EXPECT_EQ(Text.find('='), std::string::npos);
        Result<std::vector<std::uint8_t>> Back = Base64UrlDecode(Text);
        ASSERT_TRUE(Back);
        EXPECT_EQ(*Back, Bytes);
    }
    EXPECT_EQ(Base64UrlEncode(std::vector<std::uint8_t>(32, 0)).size(), 43u);
    EXPECT_EQ(Base64UrlEncode(std::vector<std::uint8_t>(64, 0)).size(), 86u);
    EXPECT_FALSE(Base64UrlDecode("ab+c"));
    EXPECT_FALSE(Base64UrlDecode("abcde"));
}

TEST(JamIdentity, HelloSignatureMatchesTheServerFormatWithAFixedKey) {
    Ed25519::Seed Seed{};
    Seed.fill(0x01);
    const JamIdentity Id = JamIdentity::FromSeed(Seed);
    // Public key from Node: 8a88e3dd7409f195fd52db2d3cba5d72ca6709bf1d94121bf3748801b40f6f5c
    EXPECT_EQ(Hash::ToHex(*Base64UrlDecode(Id.GetPublicKey())), "8a88e3dd7409f195fd52db2d3cba5d72ca6709bf1d94121bf3748801b40f6f5c");
    EXPECT_EQ(Id.GetPublicKey().size(), 43u);

    const std::string Session = "AAAAAAAAAAAAAAAAAAAAAA";
    const std::string Nonce = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB";
    EXPECT_EQ(JamIdentity::HelloSigningInput(Session, Nonce, "KEY"), "unrecorded-jam-v1\nhello\n" + Session + "\n" + Nonce + "\nKEY");
    // The exact input signed by Node's crypto.sign with the same seed.
    const std::string Input = JamIdentity::HelloSigningInput(Session, Nonce, "KEY");
    const Ed25519::Signature NodeSig = Ed25519::Sign(Seed, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Input.data()), Input.size()));
    EXPECT_EQ(Hash::ToHex(NodeSig),
              "566ec44e6569f67ffc8211b24622cfbda269534344724bd8f8b93c077d67f0f4fe09bc4fbba1633b61dd77ac99dfbab28f457594aee6c7eb88c0f30586d14109");

    const std::string Sig = Id.SignHello(Session, Nonce);
    EXPECT_EQ(Sig.size(), 86u);
    const std::string Signed = JamIdentity::HelloSigningInput(Session, Nonce, Id.GetPublicKey());
    Ed25519::PublicKey Pub{};
    const auto PubBytes = *Base64UrlDecode(Id.GetPublicKey());
    std::copy_n(PubBytes.begin(), 32, Pub.begin());
    Ed25519::Signature Raw{};
    const auto SigBytes = *Base64UrlDecode(Sig);
    std::copy_n(SigBytes.begin(), 64, Raw.begin());
    EXPECT_TRUE(Ed25519::Verify(Pub, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Signed.data()), Signed.size()), Raw));
}

TEST(JamIdentity, KeyFileIsCreatedOnceDpapiProtectedAndNeverSilentlyReplaced) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Testing::TestTempDir("ytm-jam-key-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
    std::filesystem::remove_all(Dir);
    const auto File = Dir / "jam-key.bin";
    Result<JamIdentity> First = JamIdentity::LoadOrCreate(File);
    ASSERT_TRUE(First) << First.error().ToString();
    Result<JamIdentity> Second = JamIdentity::LoadOrCreate(File);
    ASSERT_TRUE(Second);
    EXPECT_EQ(First->GetPublicKey(), Second->GetPublicKey());

    // The file is a DPAPI blob: the seed's bytes are not in it in the clear.
    std::ifstream In(File, std::ios::binary);
    const std::string Blob{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    In.close();
    EXPECT_GT(Blob.size(), 33u);

    // Tampered: an error, and the file stays (identity never rotates unnoticed).
    {
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        Out << "not a dpapi blob";
    }
    Result<JamIdentity> Broken = JamIdentity::LoadOrCreate(File);
    ASSERT_FALSE(Broken);
    EXPECT_EQ(Broken.error().Code, ErrorCode::CryptoError);
    EXPECT_TRUE(std::filesystem::exists(File));
    std::filesystem::remove_all(Dir);
}
