#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include <windows.h>
#include <dpapi.h>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Crypto/SecretProtector.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// M0-09 (ADR-0140). TPM cases use a per-process test key name and delete it afterwards, so they
// never touch the real profile's key; without a usable TPM they skip. Files live in the test process's own scratch folder (Testing::TestTempDir).

namespace {
    /** A TPM key name private to this test process. */
    std::wstring TestKeyName(const wchar_t* Tag) { return std::wstring(L"Unrecorded-SecretWrap-test-") + Tag + L"-" + std::to_wstring(GetCurrentProcessId()); }

    /** Deletes the test key when the test ends. */
    struct KeyCleanup {
        std::wstring Name;
        ~KeyCleanup() { (void)SecretProtector::DeleteTpmKey(Name); }
    };

    std::vector<std::uint8_t> Bytes(const std::string& Text) { return {Text.begin(), Text.end()}; }

    std::filesystem::path Scratch(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-secret-tests") / Name;
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    std::vector<std::uint8_t> ReadAll(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    /** A pre-ADR-0140 file: a bare DPAPI blob with the given entropy. */
    void WriteLegacyBlob(const std::filesystem::path& Path, const std::string& Entropy, std::vector<std::uint8_t> Plain) {
        DATA_BLOB In{static_cast<DWORD>(Plain.size()), Plain.data()};
        DATA_BLOB Ent{static_cast<DWORD>(Entropy.size()), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy.data()))};
        DATA_BLOB Out{};
        ASSERT_TRUE(CryptProtectData(&In, L"legacy", &Ent, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out));
        std::ofstream(Path, std::ios::binary).write(reinterpret_cast<const char*>(Out.pbData), Out.cbData);
        LocalFree(Out.pbData);
    }
} // namespace

TEST(SecretProtector, DpapiOnlyRoundTripKeepsTheLegacyFormat) {
    const SecretProtector Protector("test-entropy", SecretProtectorOptions{.bUseTpm = false});
    const auto Plain = Bytes("session-secret");
    Result<std::vector<std::uint8_t>> Blob = Protector.Protect(Plain, L"t");
    ASSERT_TRUE(Blob) << Blob.error().ToString();
    EXPECT_EQ(SecretProtector::DetectFormat(*Blob), SecretFormat::DpapiOnly);
    EXPECT_FALSE(Protector.WillUseTpm());
    Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(*Blob);
    ASSERT_TRUE(Opened) << Opened.error().ToString();
    EXPECT_EQ(Opened->Plain, Plain);
    EXPECT_EQ(Opened->Format, SecretFormat::DpapiOnly);
    // The entropy is part of the binding.
    EXPECT_FALSE(SecretProtector("other-entropy", SecretProtectorOptions{.bUseTpm = false}).Unprotect(*Blob));
}

TEST(SecretProtector, TpmWrappedRoundTripAndTamperDetection) {
    const KeyCleanup Cleanup{TestKeyName(L"roundtrip")};
    const SecretProtector Protector("test-entropy", SecretProtectorOptions{.bUseTpm = true, .KeyName = Cleanup.Name});
    if (!Protector.WillUseTpm()) {
        GTEST_SKIP() << "no usable TPM (Microsoft Platform Crypto Provider) on this machine";
    }
    const auto Plain = Bytes("SAPISID=abc; SID=def");
    Result<std::vector<std::uint8_t>> Blob = Protector.Protect(Plain, L"t");
    ASSERT_TRUE(Blob) << Blob.error().ToString();
    ASSERT_EQ(SecretProtector::DetectFormat(*Blob), SecretFormat::TpmWrapped);
    const auto Start = std::chrono::steady_clock::now();
    Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(*Blob);
    const auto UnwrapMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
    ASSERT_TRUE(Opened) << Opened.error().ToString();
    EXPECT_EQ(Opened->Plain, Plain);
    EXPECT_EQ(Opened->Format, SecretFormat::TpmWrapped);
    RecordProperty("UnwrapMs", static_cast<int>(UnwrapMs)); // docs/PERFORMANCE.md (ADR-0140)
    std::printf("TPM unwrap took %lld ms\n", static_cast<long long>(UnwrapMs));

    // Any modification (header, wrapped key, nonce, ciphertext, tag) is refused.
    for (const std::size_t Offset : {std::size_t{5}, std::size_t{20}, Blob->size() / 2, Blob->size() - 1}) {
        std::vector<std::uint8_t> Tampered = *Blob;
        Tampered[Offset] ^= 0x40;
        EXPECT_FALSE(Protector.Unprotect(Tampered)) << "offset " << Offset;
    }
    std::vector<std::uint8_t> Truncated(Blob->begin(), Blob->begin() + static_cast<std::ptrdiff_t>(Blob->size() - 20));
    EXPECT_FALSE(Protector.Unprotect(Truncated));
}

TEST(SecretProtector, ABlobIsUselessOnceTheTpmKeyIsGone) {
    // What another machine (or a cleared TPM) sees: DPAPI alone is no longer enough.
    const std::wstring Name = TestKeyName(L"gone");
    const KeyCleanup Cleanup{Name};
    const SecretProtector Protector("test-entropy", SecretProtectorOptions{.bUseTpm = true, .KeyName = Name});
    if (!Protector.WillUseTpm()) {
        GTEST_SKIP() << "no usable TPM";
    }
    Result<std::vector<std::uint8_t>> Blob = Protector.Protect(Bytes("x"), L"t");
    ASSERT_TRUE(Blob);
    ASSERT_TRUE(SecretProtector::DeleteTpmKey(Name));
    Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(*Blob);
    ASSERT_FALSE(Opened);
    EXPECT_EQ(Opened.error().Code, ErrorCode::CryptoError) << "a missing key is permanent, not transient";
}

TEST(SecretProtector, HostileHeadersAreRejectedWithoutTouchingTheTpm) {
    const SecretProtector Protector("test-entropy", SecretProtectorOptions{.bUseTpm = false});
    const auto Header = [](std::uint8_t Version, std::uint8_t Oaep, const std::wstring& Name, std::size_t WrappedBytes) {
        std::vector<std::uint8_t> B = {'U', 'N', 'R', 'T', Version, Oaep};
        const std::size_t NameBytes = Name.size() * 2;
        B.push_back(static_cast<std::uint8_t>(NameBytes & 0xFF));
        B.push_back(static_cast<std::uint8_t>(NameBytes >> 8));
        const auto* N = reinterpret_cast<const std::uint8_t*>(Name.data());
        B.insert(B.end(), N, N + NameBytes);
        B.push_back(static_cast<std::uint8_t>(WrappedBytes & 0xFF));
        B.push_back(static_cast<std::uint8_t>(WrappedBytes >> 8));
        B.resize(B.size() + WrappedBytes + 12 + 16, 0);
        return B;
    };
    EXPECT_FALSE(Protector.Unprotect(Header(9, 1, L"k", 256))) << "unknown version";
    EXPECT_FALSE(Protector.Unprotect(Header(1, 7, L"k", 256))) << "unknown padding";
    EXPECT_FALSE(Protector.Unprotect(Header(1, 1, L"..\\..\\evil key", 256))) << "key names are plain identifiers";
    EXPECT_FALSE(Protector.Unprotect(Header(1, 1, std::wstring(200, L'a'), 256))) << "key name too long";
    EXPECT_FALSE(Protector.Unprotect(Header(1, 1, L"k", 4096))) << "wrapped key too long";
    std::vector<std::uint8_t> Short = {'U', 'N', 'R', 'T', 1};
    EXPECT_FALSE(Protector.Unprotect(Short));
    EXPECT_FALSE(Protector.Unprotect(Bytes("plain text, not a blob")));
}

TEST(SecretProtector, DefaultKeyNameIsolatesOverrideHomes) {
    // ctest sets YTM_DESKTOP_HOME, so tests never share the real profile's key.
    EXPECT_NE(SecretProtector::DefaultKeyName(), L"Unrecorded-SecretWrap-v1");
    EXPECT_TRUE(SecretProtector::DefaultKeyName().starts_with(L"Unrecorded-SecretWrap-v1-home-"));
}

TEST(SecretProtector, CredentialStoreMigratesALegacyBlob) {
    const KeyCleanup Cleanup{TestKeyName(L"cookies")};
    const SecretProtectorOptions Options{.bUseTpm = true, .KeyName = Cleanup.Name};
    if (!SecretProtector("probe", Options).WillUseTpm()) {
        GTEST_SKIP() << "no usable TPM";
    }
    const auto Dir = Scratch("cookies");
    WriteLegacyBlob(Dir / "cookies.bin", "unsignedhx.ytm-desktop.cookies.v1", Bytes(R"({"SAPISID":"legacy-value"})"));
    ASSERT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "cookies.bin")), SecretFormat::DpapiOnly);

    const CredentialStore Store(Dir / "cookies.bin", Options);
    Result<CookieJar> Jar = Store.Load();
    ASSERT_TRUE(Jar) << Jar.error().ToString();
    EXPECT_EQ(Jar->Size(), 1u);
    EXPECT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "cookies.bin")), SecretFormat::TpmWrapped) << "migrated in place";
    Result<CookieJar> Again = Store.Load();
    ASSERT_TRUE(Again) << Again.error().ToString();
    EXPECT_EQ(Again->Size(), 1u);
    EXPECT_FALSE(std::filesystem::exists(Dir / "cookies.bin.tmp"));
}

TEST(SecretProtector, CredentialStoreWithoutTpmStillWorks) {
    const auto Dir = Scratch("cookies-no-tpm");
    const CredentialStore Store(Dir / "cookies.bin", SecretProtectorOptions{.bUseTpm = false});
    CookieJar Jar;
    Jar.Set("SAPISID", "v");
    ASSERT_TRUE(Store.Save(Jar));
    EXPECT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "cookies.bin")), SecretFormat::DpapiOnly);
    Result<CookieJar> Loaded = Store.Load();
    ASSERT_TRUE(Loaded) << Loaded.error().ToString();
    EXPECT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "cookies.bin")), SecretFormat::DpapiOnly) << "no TPM allowed: no migration";
}

TEST(SecretProtector, CacheKeyMigrationKeepsCachedAudioReadable) {
    // The cache uses the default protector, whose key name is isolated per override home.
    if (!SecretProtector("probe").WillUseTpm()) {
        GTEST_SKIP() << "no usable TPM";
    }
    const auto Dir = Scratch("cache");
    const std::vector<std::uint8_t> Audio(70'000, 0x3C);
    {
        // Seed a cache whose key file is then rewritten in the legacy DPAPI-only form.
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "audio_cache_key.bin", 10'000'000);
        ASSERT_TRUE(Cache) << Cache.error().ToString();
        ASSERT_TRUE((*Cache)->Store("migrateKEY1", std::span(Audio), 140));
    }
    const SecretProtector Default(std::string_view("unsignedhx.ytm-desktop.cache-key.v1"));
    Result<SecretProtector::Unprotected> Key = Default.Unprotect(ReadAll(Dir / "audio_cache_key.bin"));
    ASSERT_TRUE(Key) << Key.error().ToString();
    ASSERT_EQ(Key->Format, SecretFormat::TpmWrapped);
    WriteLegacyBlob(Dir / "audio_cache_key.bin", "unsignedhx.ytm-desktop.cache-key.v1", Key->Plain);
    ASSERT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "audio_cache_key.bin")), SecretFormat::DpapiOnly);

    auto Reopened = AudioCacheManager::Create(Dir / "audio", Dir / "audio_cache_key.bin", 10'000'000);
    ASSERT_TRUE(Reopened) << Reopened.error().ToString();
    EXPECT_TRUE((*Reopened)->IsCached("migrateKEY1")) << "same key bytes: the cache survives the migration";
    EXPECT_TRUE((*Reopened)->Open("migrateKEY1")) << "and the file still decrypts";
    EXPECT_EQ(SecretProtector::DetectFormat(ReadAll(Dir / "audio_cache_key.bin")), SecretFormat::TpmWrapped);
}
