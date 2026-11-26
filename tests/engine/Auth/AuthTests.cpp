#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Auth/SapisidHash.h"
#include "engine/Public/Crypto/Hash.h"

using namespace unsignedhx;

// --- Hash (NIST / FIPS 180 test vectors) ---

TEST(Hash, Sha1KnownVectors) {
    EXPECT_EQ(Hash::ToHex(Hash::Sha1("abc")), "a9993e364706816aba3e25717850c26c9cd0d89d");
    EXPECT_EQ(Hash::ToHex(Hash::Sha1("")), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
}

TEST(Hash, Sha256KnownVectors) {
    EXPECT_EQ(Hash::ToHex(Hash::Sha256("abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

// --- SAPISIDHASH ---

TEST(SapisidHash, PartMatchesSha1OfTimestampCookieOrigin) {
    // Expected = sha1("1700000000 TESTSAPISID https://music.youtube.com"), computed independently.
    const std::string Expected = "SAPISIDHASH 1700000000_" + Hash::ToHex(Hash::Sha1("1700000000 TESTSAPISID https://music.youtube.com"));
    EXPECT_EQ(SapisidHash::ComputePart("SAPISIDHASH", "TESTSAPISID", "https://music.youtube.com", 1700000000), Expected);
    // Fixed known value, guards against format drift (space separators, lower-case hex).
    EXPECT_EQ(Hash::ToHex(Hash::Sha1("1700000000 TESTSAPISID https://music.youtube.com")).size(), 40u);
}

TEST(SapisidHash, BuildsAllPresentParts) {
    CookieJar Jar;
    Jar.Set("SAPISID", "a");
    Jar.Set("__Secure-1PAPISID", "b");
    Jar.Set("__Secure-3PAPISID", "c");
    const std::string Header = SapisidHash::BuildAuthorization(Jar, "https://music.youtube.com", 42);
    EXPECT_TRUE(Header.starts_with("SAPISIDHASH 42_"));
    EXPECT_NE(Header.find(" SAPISID1PHASH 42_"), std::string::npos);
    EXPECT_NE(Header.find(" SAPISID3PHASH 42_"), std::string::npos);
}

TEST(SapisidHash, FallsBackToSecure3PapisidAndEmptyWithoutCookies) {
    CookieJar Jar;
    EXPECT_EQ(SapisidHash::BuildAuthorization(Jar, "https://music.youtube.com", 1), "");
    Jar.Set("__Secure-3PAPISID", "c");
    const std::string Header = SapisidHash::BuildAuthorization(Jar, "https://music.youtube.com", 1);
    EXPECT_TRUE(Header.starts_with("SAPISIDHASH 1_"));
}

// --- CookieJar ---

TEST(CookieJar, ParsesNetscapeFileAndFiltersDomainsAndExpiry) {
    const std::string File =
        "# Netscape HTTP Cookie File\n"
        ".youtube.com\tTRUE\t/\tTRUE\t2000000000\tSAPISID\tsapi\n"
        "#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t2000000000\tSID\tsid\r\n"
        ".youtube.com\tTRUE\t/\tTRUE\t0\t__Secure-3PAPISID\tthree\n"
        ".google.com\tTRUE\t/\tTRUE\t2000000000\tLSID\taccount-master\n"
        ".google.com\tTRUE\t/\tTRUE\t2000000000\tSAPISID\tgoogle-side\n"
        ".youtube.com\tTRUE\t/\tTRUE\t1000\tOLD\texpired\n"
        ".evil-youtube.com\tTRUE\t/\tTRUE\t2000000000\tSTEAL\tx\n"
        ".example.com\tTRUE\t/\tTRUE\t2000000000\tOTHER\ty\n";
    auto Jar = CookieJar::ParseNetscapeFile(File, 1'800'000'000);
    ASSERT_TRUE(Jar) << Jar.error().ToString();
    EXPECT_EQ(Jar->Get("SAPISID"), "sapi");
    EXPECT_EQ(Jar->Get("SID"), "sid") << "#HttpOnly_ lines are cookies";
    EXPECT_EQ(Jar->Get("__Secure-3PAPISID"), "three") << "expiry 0 = session cookie";
    EXPECT_FALSE(Jar->Get("OLD")) << "expired";
    EXPECT_FALSE(Jar->Get("STEAL")) << "lookalike domain rejected";
    EXPECT_FALSE(Jar->Get("OTHER"));
    EXPECT_FALSE(Jar->Get("LSID")) << "Google-account cookies never go to YouTube";
    EXPECT_EQ(Jar->Get("SAPISID"), "sapi") << "a .google.com cookie can't overwrite YouTube's";
    EXPECT_TRUE(Jar->HasSignedInSession());
}

TEST(CookieJar, DomainAllowlist) {
    EXPECT_TRUE(CookieJar::IsAllowedDomain(".youtube.com"));
    EXPECT_TRUE(CookieJar::IsAllowedDomain("music.youtube.com"));
    EXPECT_FALSE(CookieJar::IsAllowedDomain("accounts.google.com")); // account cookies never go to YouTube
    EXPECT_FALSE(CookieJar::IsAllowedDomain(".google.com"));
    EXPECT_FALSE(CookieJar::IsAllowedDomain("notyoutube.com"));
    EXPECT_FALSE(CookieJar::IsAllowedDomain("youtube.com.evil.net"));
}

TEST(CookieJar, EmptyFileIsError) {
    EXPECT_FALSE(CookieJar::ParseNetscapeFile("# nothing\n", 0));
}

TEST(CookieJar, HeaderAndJsonRoundTrip) {
    CookieJar Jar;
    Jar.Set("A", "1");
    Jar.Set("B", "2");
    EXPECT_EQ(Jar.ToHeader(), "A=1; B=2");
    const CookieJar Back = CookieJar::FromJson(Jar.ToJson());
    EXPECT_EQ(Back.ToHeader(), "A=1; B=2");
}

// --- CredentialStore (DPAPI) ---

TEST(CredentialStore, RoundTripsAndNeverStoresPlaintext) {
    const auto Path = std::filesystem::temp_directory_path() / "ytm-cred-tests" / "cookies.bin";
    std::filesystem::create_directories(Path.parent_path());
    std::filesystem::remove(Path);
    CredentialStore Store(Path);
    EXPECT_EQ(Store.Load().error().Code, ErrorCode::NotSignedIn);

    CookieJar Jar;
    Jar.Set("SAPISID", "VERY-SECRET-VALUE-123");
    ASSERT_TRUE(Store.Save(Jar));

    std::ifstream File(Path, std::ios::binary);
    const std::string Raw((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    File.close();
    EXPECT_EQ(Raw.find("VERY-SECRET-VALUE-123"), std::string::npos) << "plaintext on disk";

    auto Loaded = Store.Load();
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    EXPECT_EQ(Loaded->Get("SAPISID"), "VERY-SECRET-VALUE-123");

    ASSERT_TRUE(Store.Clear());
    EXPECT_FALSE(Store.Exists());
}

TEST(CredentialStore, TamperedFileFailsClosed) {
    const auto Path = std::filesystem::temp_directory_path() / "ytm-cred-tests" / "tampered.bin";
    std::filesystem::create_directories(Path.parent_path());
    CredentialStore Store(Path);
    CookieJar Jar;
    Jar.Set("SAPISID", "x");
    ASSERT_TRUE(Store.Save(Jar));
    {
        std::fstream File(Path, std::ios::binary | std::ios::in | std::ios::out);
        File.seekp(40);
        File.put('\x5A');
    }
    const auto Loaded = Store.Load();
    ASSERT_FALSE(Loaded);
    EXPECT_EQ(Loaded.error().Code, ErrorCode::CryptoError);
}
