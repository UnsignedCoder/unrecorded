#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "tests/engine/Api/FakeAndroidHost.h"

// The UNRA envelope (ADR-0287): SecretProtector's Android half, tested on the desktop through
// the fake host. The real Keystore runs the same code on the emulator (instrumented tests).

using namespace unsignedhx;
using unsignedhx::test::FakeAndroidHost;

namespace {
    std::span<const std::uint8_t> Bytes(const std::string& S) { return {reinterpret_cast<const std::uint8_t*>(S.data()), S.size()}; }
    constexpr std::string_view Alias = KeystoreEnvelope::DefaultKeyAlias;
} // namespace

TEST(KeystoreEnvelope, RoundTripsAndRecordsTheLevel) {
    FakeAndroidHost Host;
    Host.Level = HostKeyLevel::StrongBox;
    const std::string Secret = "SAPISID=abc; HSID=def";
    Result<std::vector<std::uint8_t>> Blob = KeystoreEnvelope::Seal(Host, Alias, "cookies", Bytes(Secret));
    ASSERT_TRUE(Blob) << Blob.error().ToString();
    ASSERT_EQ(Blob->size(), KeystoreEnvelope::HeaderBytes + KeystoreEnvelope::IvBytes + Secret.size() + KeystoreEnvelope::TagBytes);
    EXPECT_EQ(std::string(Blob->begin(), Blob->begin() + 4), "UNRA");
    EXPECT_EQ((*Blob)[4], 1);
    EXPECT_EQ((*Blob)[5], static_cast<std::uint8_t>(HostKeyLevel::StrongBox));
    EXPECT_TRUE(KeystoreEnvelope::LooksLike(*Blob));
    EXPECT_EQ(std::search(Blob->begin(), Blob->end(), Secret.begin(), Secret.end()), Blob->end()) << "no plaintext in the blob";

    Result<KeystoreEnvelope::Opened> Opened = KeystoreEnvelope::Open(Host, Alias, "cookies", *Blob);
    ASSERT_TRUE(Opened) << Opened.error().ToString();
    EXPECT_EQ(std::string(Opened->Plain.begin(), Opened->Plain.end()), Secret);
    EXPECT_EQ(Opened->Level, HostKeyLevel::StrongBox);
}

TEST(KeystoreEnvelope, EmptySecretRoundTrips) {
    FakeAndroidHost Host;
    Result<std::vector<std::uint8_t>> Blob = KeystoreEnvelope::Seal(Host, Alias, "cache key", {});
    ASSERT_TRUE(Blob);
    Result<KeystoreEnvelope::Opened> Opened = KeystoreEnvelope::Open(Host, Alias, "cache key", *Blob);
    ASSERT_TRUE(Opened);
    EXPECT_TRUE(Opened->Plain.empty());
}

TEST(KeystoreEnvelope, PurposeIsBound) {
    FakeAndroidHost Host;
    Result<std::vector<std::uint8_t>> Blob = KeystoreEnvelope::Seal(Host, Alias, "cookies", Bytes("secret"));
    ASSERT_TRUE(Blob);
    Result<KeystoreEnvelope::Opened> Wrong = KeystoreEnvelope::Open(Host, Alias, "jam key", *Blob);
    ASSERT_FALSE(Wrong);
    EXPECT_EQ(Wrong.error().Code, ErrorCode::CryptoError);
}

TEST(KeystoreEnvelope, TamperingFails) {
    FakeAndroidHost Host;
    Result<std::vector<std::uint8_t>> Blob = KeystoreEnvelope::Seal(Host, Alias, "cookies", Bytes("secret value"));
    ASSERT_TRUE(Blob);
    // Version byte, an IV byte, a ciphertext byte, a tag byte.
    for (const std::size_t Index : {std::size_t{4}, std::size_t{6}, KeystoreEnvelope::HeaderBytes + KeystoreEnvelope::IvBytes, Blob->size() - 1}) {
        std::vector<std::uint8_t> Bad = *Blob;
        Bad[Index] ^= 0x01;
        Result<KeystoreEnvelope::Opened> Opened = KeystoreEnvelope::Open(Host, Alias, "cookies", Bad);
        ASSERT_FALSE(Opened) << "byte " << Index;
        EXPECT_EQ(Opened.error().Code, ErrorCode::CryptoError) << "byte " << Index;
    }
    std::vector<std::uint8_t> UnknownLevel = *Blob;
    UnknownLevel[5] = 9;
    EXPECT_EQ(KeystoreEnvelope::Open(Host, Alias, "cookies", UnknownLevel).error().Code, ErrorCode::CryptoError);
    std::vector<std::uint8_t> Truncated(Blob->begin(), Blob->begin() + KeystoreEnvelope::HeaderBytes + KeystoreEnvelope::IvBytes + 3);
    EXPECT_EQ(KeystoreEnvelope::Open(Host, Alias, "cookies", Truncated).error().Code, ErrorCode::CryptoError);
    EXPECT_EQ(KeystoreEnvelope::Open(Host, Alias, "cookies", {}).error().Code, ErrorCode::CryptoError);
}

TEST(KeystoreEnvelope, LostKeyIsKeyLost) {
    FakeAndroidHost Host;
    Result<std::vector<std::uint8_t>> Blob = KeystoreEnvelope::Seal(Host, Alias, "cookies", Bytes("secret"));
    ASSERT_TRUE(Blob);
    Host.LoseKey(std::string(Alias));
    Result<KeystoreEnvelope::Opened> Opened = KeystoreEnvelope::Open(Host, Alias, "cookies", *Blob);
    ASSERT_FALSE(Opened);
    EXPECT_EQ(Opened.error().Code, ErrorCode::KeyLost);
}

TEST(KeystoreEnvelope, RejectsBadArguments) {
    FakeAndroidHost Host;
    EXPECT_EQ(KeystoreEnvelope::Seal(Host, "", "cookies", Bytes("x")).error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(KeystoreEnvelope::Seal(Host, Alias, "", Bytes("x")).error().Code, ErrorCode::InvalidArgument);
    const std::vector<std::uint8_t> Huge(KeystoreEnvelope::MaxPlainBytes + 1, 0);
    EXPECT_EQ(KeystoreEnvelope::Seal(Host, Alias, "cookies", Huge).error().Code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(KeystoreEnvelope::LooksLike(Bytes("UNRT\x01\x00")));
    EXPECT_FALSE(KeystoreEnvelope::LooksLike(Bytes("UNR")));
}

namespace {
    /** A host whose Seal answers with a wrong-sized IV: the envelope must refuse it. */
    class BadSealHost final : public test::FakeAndroidHost {
    public:
        Result<HostSealed> Seal(std::string_view KeyAlias, std::span<const std::uint8_t> Plain, std::span<const std::uint8_t> Aad) override {
            Result<HostSealed> Out = FakeAndroidHost::Seal(KeyAlias, Plain, Aad);
            if (Out) {
                Out->Iv.resize(8);
            }
            return Out;
        }
    };
} // namespace

TEST(KeystoreEnvelope, RefusesAMalformedSeal) {
    BadSealHost Host;
    EXPECT_EQ(KeystoreEnvelope::Seal(Host, Alias, "cookies", Bytes("x")).error().Code, ErrorCode::CryptoError);
}

TEST(KeystoreEnvelope, ProcessHostIsSharedAndClearable) {
    auto Host = std::make_shared<FakeAndroidHost>();
    KeystoreEnvelope::SetProcessHost(Host);
    EXPECT_EQ(KeystoreEnvelope::GetProcessHost(), Host);
    KeystoreEnvelope::SetProcessHost(nullptr);
    EXPECT_EQ(KeystoreEnvelope::GetProcessHost(), nullptr);
}
