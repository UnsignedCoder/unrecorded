#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <dpapi.h>
#else
#include <sys/mman.h>
#endif

#include <nlohmann/json.hpp>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/EncryptedFile.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"
#include "../Audio/AacTestFile.h"
#include "tests/common/TestTempDir.h"
#include "tests/common/SecretStorage.h"

using namespace unsignedhx;

namespace {

    std::filesystem::path Fresh(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-cache-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    std::vector<std::uint8_t> Pattern(std::size_t N) {
        std::vector<std::uint8_t> V(N);
        for (std::size_t I = 0; I < N; ++I) { V[I] = static_cast<std::uint8_t>((I * 7919) >> 3); }
        return V;
    }

    std::string ReadText(const std::filesystem::path& P) {
        std::ifstream F(P, std::ios::binary);
        return {std::istreambuf_iterator<char>(F), std::istreambuf_iterator<char>()};
    }

    AesGcm TestCipher() {
        return std::move(*AesGcm::Create(std::vector<std::uint8_t>(32, 0x42)));
    }
} // namespace

// The GCM specification vectors live in tests/engine/Crypto/CryptoVectors.cpp (run on both backends).

TEST(AesGcm, AnyModificationFailsAuthentication) {
    const AesGcm Cipher = TestCipher();
    const std::vector<std::uint8_t> Nonce(12, 1), Aad = {9, 9}, Plain = Pattern(100);
    auto Sealed = *Cipher.Seal(Nonce, Aad, Plain);
    auto Flipped = Sealed;
    Flipped[10] ^= 1;
    EXPECT_FALSE(Cipher.Open(Nonce, Aad, Flipped)) << "ciphertext bit flip";
    EXPECT_FALSE(Cipher.Open(Nonce, std::vector<std::uint8_t>{9, 8}, Sealed)) << "different AAD";
    EXPECT_FALSE(Cipher.Open(std::vector<std::uint8_t>(12, 2), Aad, Sealed)) << "different nonce";
    auto WrongKey = AesGcm::Create(std::vector<std::uint8_t>(32, 0x43));
    EXPECT_FALSE(WrongKey->Open(Nonce, Aad, Sealed)) << "different key";
}

TEST(AesGcm, TamperedEmptyMessageFailsAuthentication) {
    // CNG skips the tag check when the output buffer is null, so an empty plaintext needs care.
    const AesGcm Cipher = TestCipher();
    const std::vector<std::uint8_t> Nonce(12, 3), Aad = {1, 2, 3};
    auto Sealed = *Cipher.Seal(Nonce, Aad, {});
    ASSERT_EQ(Sealed.size(), AesGcm::TagBytes);
    auto Opened = Cipher.Open(Nonce, Aad, Sealed);
    ASSERT_TRUE(Opened);
    EXPECT_TRUE(Opened->empty());
    auto Flipped = Sealed;
    Flipped[0] ^= 1;
    EXPECT_FALSE(Cipher.Open(Nonce, Aad, Flipped)) << "tag bit flip";
    EXPECT_FALSE(Cipher.Open(Nonce, {}, Sealed)) << "different AAD";
    EXPECT_FALSE(Cipher.Open(Nonce, Aad, std::vector<std::uint8_t>(AesGcm::TagBytes, 0))) << "forged zero tag";
}

TEST(EncryptedFile, RandomAccessReadsAndNoPlaintextOnDisk) {
    const auto Dir = Fresh("random");
    const auto Path = Dir / "x.ytmc";
    const auto Cipher = std::make_shared<const AesGcm>(TestCipher());
    std::vector<std::uint8_t> Plain = Pattern(300'000);
    const std::string Marker = "THIS-IS-PLAINTEXT-MARKER";
    std::copy(Marker.begin(), Marker.end(), Plain.begin() + 1000);
    ASSERT_TRUE(EncryptedFile::Write(Path, *Cipher, "vid", Plain, 64 * 1024));
    EXPECT_EQ(ReadText(Path).find(Marker), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(Dir / "x.ytmc.tmp"));

    auto Source = EncryptedByteSource::Open(Path, Cipher, "vid");
    ASSERT_TRUE(Source) << Source.error().ToString();
    EXPECT_EQ((*Source)->Size(), 300'000u);
    for (const std::uint64_t Offset : {0ull, 65'530ull, 131'072ull, 299'000ull}) {
        std::vector<std::uint8_t> Out(2000);
        auto Got = (*Source)->ReadAt(Offset, std::as_writable_bytes(std::span(Out)));
        ASSERT_TRUE(Got);
        const std::size_t Expected = std::min<std::size_t>(2000, 300'000 - static_cast<std::size_t>(Offset));
        ASSERT_EQ(*Got, Expected);
        EXPECT_TRUE(std::equal(Out.begin(), Out.begin() + static_cast<std::ptrdiff_t>(Expected), Plain.begin() + static_cast<std::ptrdiff_t>(Offset)));
    }
}

TEST(EncryptedFile, TamperTruncationExtensionAndChunkSwapAreRejected) {
    const auto Dir = Fresh("tamper");
    const auto Cipher = std::make_shared<const AesGcm>(TestCipher());
    const std::vector<std::uint8_t> Plain = Pattern(200'000);
    const std::uint64_t ChunkOnDisk = 64 * 1024 + 16;
    auto MakeFile = [&](const char* Name) { const auto P = Dir / Name; EXPECT_TRUE(EncryptedFile::Write(P, *Cipher, "sameId", Plain, 64 * 1024)); return P; };
    auto ReadAll = [&](const std::filesystem::path& P) {
        auto S = EncryptedByteSource::Open(P, Cipher, "sameId");
        if (!S) { return false; }
        std::vector<std::uint8_t> Out(200'000);
        return static_cast<bool>((*S)->ReadAt(0, std::as_writable_bytes(std::span(Out))));
    };

    const auto Flip = MakeFile("flip.ytmc");
    { std::fstream F(Flip, std::ios::binary | std::ios::in | std::ios::out); F.seekp(5000); F.put('\x7f'); }
    EXPECT_FALSE(ReadAll(Flip)) << "bit flip";

    const auto Trunc = MakeFile("trunc.ytmc");
    std::filesystem::resize_file(Trunc, EncryptedFile::HeaderBytes + 2 * ChunkOnDisk); // drop the tail chunks
    EXPECT_FALSE(ReadAll(Trunc)) << "truncation";

    const auto Ext = MakeFile("ext.ytmc");
    { std::ofstream F(Ext, std::ios::binary | std::ios::app); F << "extra"; }
    EXPECT_FALSE(ReadAll(Ext)) << "extension";

    const auto Swap = MakeFile("swap.ytmc");
    {
        std::string Bytes = ReadText(Swap);
        const std::size_t A = EncryptedFile::HeaderBytes, B = A + ChunkOnDisk;
        std::swap_ranges(Bytes.begin() + static_cast<std::ptrdiff_t>(A), Bytes.begin() + static_cast<std::ptrdiff_t>(A + ChunkOnDisk),
                         Bytes.begin() + static_cast<std::ptrdiff_t>(B));
        std::ofstream(Swap, std::ios::binary | std::ios::trunc) << Bytes;
    }
    EXPECT_FALSE(ReadAll(Swap)) << "chunk reorder";

    // Chunk transplanted from another file sealed under the same key (different nonce prefix/header).
    const auto Donor = MakeFile("donor.ytmc");
    const auto Victim = MakeFile("victim.ytmc");
    {
        std::string V = ReadText(Victim);
        const std::string D = ReadText(Donor);
        std::copy(D.begin() + EncryptedFile::HeaderBytes, D.begin() + static_cast<std::ptrdiff_t>(EncryptedFile::HeaderBytes + ChunkOnDisk),
                  V.begin() + EncryptedFile::HeaderBytes);
        std::ofstream(Victim, std::ios::binary | std::ios::trunc) << V;
    }
    EXPECT_FALSE(ReadAll(Victim)) << "cross-file chunk transplant";
}

TEST(AudioCacheManager, StoreOpenDecodeAndEncryptedInventory) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("manager");
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "cache_key.bin", 100ull * 1024 * 1024);
    ASSERT_TRUE(Cache) << Cache.error().ToString();

    const auto Song = Dir / "song.m4a";
    ASSERT_TRUE(Testing::WriteSineM4a(Song, 2.0, 440.0, 660.0));
    const std::string Bytes = ReadText(Song);
    ASSERT_TRUE((*Cache)->Store("dQw4w9WgXcQ", std::span(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()), 141));
    EXPECT_TRUE((*Cache)->IsCached("dQw4w9WgXcQ"));

    // File names and inventory leak nothing about what's cached.
    for (const auto& Item : std::filesystem::directory_iterator(Dir / "audio")) {
        EXPECT_EQ(Item.path().filename().string().find("dQw4w9WgXcQ"), std::string::npos);
        // M6: the name must not be the guessable SHA256(videoId) either.
        EXPECT_NE(Item.path().stem().string(), Hash::ToHex(Hash::Sha256("dQw4w9WgXcQ")));
    }
    EXPECT_EQ(ReadText(Dir / "audio" / "inventory.bin").find("dQw4w9WgXcQ"), std::string::npos);

    // Decrypt-on-read straight into the decoder.
    auto Source = (*Cache)->Open("dQw4w9WgXcQ");
    ASSERT_TRUE(Source);
    auto Decoder = CreatePlatformDecoder(*Source);
    ASSERT_TRUE(Decoder) << Decoder.error().ToString();
    std::vector<float> Pcm;
    while ((*Decoder)->DecodeNext(Pcm).value_or(0) > 0) {}
    EXPECT_NEAR(Testing::EstimateFrequency(Pcm, 0, 2, 44100.0), 440.0, 5.0);

    // Inventory survives a restart (same key).
    Cache->reset();
    auto Reopened = AudioCacheManager::Create(Dir / "audio", Dir / "cache_key.bin", 100ull * 1024 * 1024);
    ASSERT_TRUE(Reopened);
    EXPECT_TRUE((*Reopened)->IsCached("dQw4w9WgXcQ"));
    EXPECT_EQ((*Reopened)->GetInventory().at(0).Itag, 141);
}

TEST(AudioCacheManager, LruEvictionSkipsPinnedTracks) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("evict");
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 150'000);
    ASSERT_TRUE(Cache);
    const auto Data = Pattern(100'000);
    ASSERT_TRUE((*Cache)->Store("pinnedAAAAA", Data, 140));
    ASSERT_TRUE((*Cache)->SetPinned("pinnedAAAAA", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ASSERT_TRUE((*Cache)->Store("oldBBBBBBBB", Data, 140));
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ASSERT_TRUE((*Cache)->Store("newCCCCCCCC", Data, 140)); // 200k unpinned > 150k: evict the oldest unpinned
    EXPECT_TRUE((*Cache)->IsCached("pinnedAAAAA")) << "pinned is never evicted, even though oldest";
    EXPECT_FALSE((*Cache)->IsCached("oldBBBBBBBB"));
    EXPECT_TRUE((*Cache)->IsCached("newCCCCCCCC"));
    EXPECT_LE((*Cache)->GetTotalBytes() - (*Cache)->GetPinnedBytes(), 150'000u);
    ASSERT_TRUE((*Cache)->Clear(false));
    EXPECT_TRUE((*Cache)->IsCached("pinnedAAAAA"));
    EXPECT_EQ((*Cache)->GetInventory().size(), 1u);
}

TEST(AudioCacheManager, PinnedDownloadsDoNotCountTowardTheSizeLimit) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    // ADR-0240: three pinned tracks (300k) over a 250k limit used to evict every cached track.
    const auto Dir = Fresh("pinned-outside-limit");
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 250'000);
    ASSERT_TRUE(Cache);
    const auto Data = Pattern(100'000);
    for (const char* Id : {"pinned00001", "pinned00002", "pinned00003"}) {
        ASSERT_TRUE((*Cache)->Store(Id, Data, 140));
        ASSERT_TRUE((*Cache)->SetPinned(Id, true));
    }
    ASSERT_TRUE((*Cache)->Store("cachedAAAAA", Data, 140));
    ASSERT_TRUE((*Cache)->Store("cachedBBBBB", Data, 140));
    EXPECT_TRUE((*Cache)->IsCached("cachedAAAAA")) << "200k of cache fits the 250k limit; the downloads are extra";
    EXPECT_TRUE((*Cache)->IsCached("cachedBBBBB"));
    EXPECT_EQ((*Cache)->GetPinnedBytes(), 300'000u);
    EXPECT_EQ((*Cache)->GetTotalBytes(), 500'000u);

    // The limit still holds for the cache itself, and lowering it never touches a download.
    (*Cache)->SetMaxBytes(150'000);
    EXPECT_EQ((*Cache)->GetTotalBytes() - (*Cache)->GetPinnedBytes(), 100'000u);
    EXPECT_EQ((*Cache)->GetPinnedBytes(), 300'000u);

    // A released download joins the cache and the limit applies to it.
    ASSERT_TRUE((*Cache)->SetPinned("pinned00001", false));
    EXPECT_LE((*Cache)->GetTotalBytes() - (*Cache)->GetPinnedBytes(), 150'000u);
    EXPECT_EQ((*Cache)->GetPinnedBytes(), 200'000u);

    // Startup trims with the same rule.
    Cache->reset();
    auto Reopened = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 100'000);
    ASSERT_TRUE(Reopened);
    EXPECT_TRUE((*Reopened)->IsPinned("pinned00002"));
    EXPECT_TRUE((*Reopened)->IsPinned("pinned00003"));
    EXPECT_EQ((*Reopened)->GetPinnedBytes(), 200'000u);
    EXPECT_LE((*Reopened)->GetTotalBytes() - (*Reopened)->GetPinnedBytes(), 100'000u);
}

TEST(AudioCacheManager, KeepsTheTracksLoudnessAcrossRestarts) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("loudness");
    {
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 10'000'000);
        ASSERT_TRUE(Cache);
        ASSERT_TRUE((*Cache)->Store("loudAAAAAAA", Pattern(1000), 141, -7.25));
        ASSERT_TRUE((*Cache)->Store("unknownBBBB", Pattern(1000), 141));
        ASSERT_TRUE((*Cache)->Store("absurdCCCCC", Pattern(1000), 141, 1e9));
        ASSERT_TRUE((*Cache)->Store("nanDDDDDDDD", Pattern(1000), 141, std::numeric_limits<double>::quiet_NaN()));
    }
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 10'000'000);
    ASSERT_TRUE(Cache);
    EXPECT_EQ((*Cache)->GetLoudnessDb("loudAAAAAAA"), std::optional<double>(-7.25));
    EXPECT_FALSE((*Cache)->GetLoudnessDb("unknownBBBB")) << "no value is made up for a copy stored without one";
    EXPECT_FALSE((*Cache)->GetLoudnessDb("absurdCCCCC"));
    EXPECT_FALSE((*Cache)->GetLoudnessDb("nanDDDDDDDD"));
    EXPECT_FALSE((*Cache)->GetLoudnessDb("notCachedEE"));
}

TEST(AudioCacheManager, LostKeyWipesUnreadableCache) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("lostkey");
    {
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 1'000'000);
        ASSERT_TRUE((*Cache)->Store("someVideo01", Pattern(10'000), 140));
    }
    std::filesystem::remove(Dir / "key.bin"); // e.g. profile restored on another machine
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 1'000'000);
    ASSERT_TRUE(Cache);
    EXPECT_FALSE((*Cache)->IsCached("someVideo01"));
    std::size_t Files = 0;
    for (const auto& Item : std::filesystem::directory_iterator(Dir / "audio")) { Files += Item.path().extension() == ".ytmc" ? 1 : 0; }
    EXPECT_EQ(Files, 0u) << "undecryptable files removed";
}

#if defined(_WIN32)
// ADR-0238: a key file that exists but can't be read right now (locked by a scanner or a backup
// tool) read as empty, which looked like an unusable key: a new key was made and the cache wiped.
TEST(AudioCacheManager, ALockedKeyFileIsAnErrorNotANewKey) {
    const auto Dir = Fresh("lockedkey");
    {
        auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 1'000'000);
        ASSERT_TRUE(Cache);
        ASSERT_TRUE((*Cache)->Store("someVideo01", Pattern(10'000), 140));
    }
    const std::string KeyBefore = ReadText(Dir / "key.bin");
    ASSERT_FALSE(KeyBefore.empty());
    const HANDLE Lock = CreateFileW((Dir / "key.bin").c_str(), GENERIC_READ, 0 /* no sharing */, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_NE(Lock, INVALID_HANDLE_VALUE);
    auto Locked = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 1'000'000);
    CloseHandle(Lock);
    ASSERT_FALSE(Locked) << "an unreadable key file is not a lost key";
    EXPECT_EQ(Locked.error().Code, ErrorCode::IoError);
    EXPECT_EQ(ReadText(Dir / "key.bin"), KeyBefore) << "the key was kept";

    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 1'000'000);
    ASSERT_TRUE(Cache);
    EXPECT_TRUE((*Cache)->IsCached("someVideo01")) << "and the cache with it";
}
#endif // _WIN32: POSIX has no share-mode lock to make a file unreadable to its owner

// ADR-0238: the nonce and the AAD carry the chunk index as a u32; more chunks would repeat a nonce.
TEST(EncryptedFile, ChunkCountStopsBeforeTheIndexWraps) {
    EXPECT_EQ(*EncryptedFile::ChunkCount(0, 4096), 1u);
    EXPECT_EQ(*EncryptedFile::ChunkCount(4096, 4096), 1u);
    EXPECT_EQ(*EncryptedFile::ChunkCount(4097, 4096), 2u);
    EXPECT_EQ(*EncryptedFile::ChunkCount(EncryptedFile::MaxChunks * 4096, 4096), EncryptedFile::MaxChunks);
    EXPECT_FALSE(EncryptedFile::ChunkCount(EncryptedFile::MaxChunks * 4096 + 1, 4096)) << "chunk 2^32 would reuse nonce 0";
    EXPECT_FALSE(EncryptedFile::ChunkCount(~0ull, 4096)) << "no overflow in the rounding either";
    EXPECT_FALSE(EncryptedFile::ChunkCount(1, 0));
}

// ADR-0238: CNG takes 32-bit lengths; a larger span was cast down and only a prefix sealed or MACed.
// The memory is only reserved: the size check runs before anything is read.
TEST(AesGcm, InputsOver4GiBAreRefusedNotTruncated) {
    constexpr std::size_t Huge = (1ull << 32) + 16;
#if defined(_WIN32)
    void* Reserved = VirtualAlloc(nullptr, Huge, MEM_RESERVE, PAGE_NOACCESS);
    ASSERT_NE(Reserved, nullptr);
#else
    void* Reserved = mmap(nullptr, Huge, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    ASSERT_NE(Reserved, MAP_FAILED);
#endif
    const std::span<const std::uint8_t> Big(static_cast<const std::uint8_t*>(Reserved), Huge);
    const AesGcm Cipher = TestCipher();
    const std::vector<std::uint8_t> Nonce(12, 1), Small(16, 0);
    const auto Sealed = Cipher.Seal(Nonce, Small, Big);
    const auto SealedAad = Cipher.Seal(Nonce, Big, Small);
    const auto Opened = Cipher.Open(Nonce, Small, Big);
    const auto Mac = Hash::HmacSha256(Small, Big);
#if defined(_WIN32)
    VirtualFree(Reserved, 0, MEM_RELEASE);
#else
    munmap(Reserved, Huge);
#endif
    ASSERT_FALSE(Sealed);
    EXPECT_EQ(Sealed.error().Code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(SealedAad);
    EXPECT_FALSE(Opened);
    EXPECT_FALSE(Mac);
    EXPECT_TRUE(Cipher.Seal(Nonce, Small, Small)) << "ordinary sizes still work";
}

namespace {
    /** Reads every plaintext byte of a cached track. */
    std::vector<std::uint8_t> ReadTrack(AudioCacheManager& Cache, const std::string& Id) {
        auto Source = Cache.Open(Id);
        if (!Source) { return {}; }
        std::vector<std::uint8_t> Out(static_cast<std::size_t>((*Source)->Size().value_or(0)));
        auto Got = (*Source)->ReadAt(0, std::as_writable_bytes(std::span(Out)));
        return Got && *Got == Out.size() ? Out : std::vector<std::uint8_t>{};
    }

#if defined(_WIN32)
    /** Writes the DPAPI key blob exactly as the v1 manager did, holding TestCipher()'s key. */
    void WriteTestKey(const std::filesystem::path& KeyFile) {
        static constexpr char Entropy[] = "unsignedhx.ytm-desktop.cache-key.v1";
        std::vector<std::uint8_t> Key(32, 0x42);
        DATA_BLOB In{static_cast<DWORD>(Key.size()), Key.data()};
        DATA_BLOB EntropyBlob{static_cast<DWORD>(sizeof(Entropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy))};
        DATA_BLOB Out{};
        ASSERT_TRUE(CryptProtectData(&In, L"test", &EntropyBlob, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out));
        std::ofstream(KeyFile, std::ios::binary).write(reinterpret_cast<const char*>(Out.pbData), Out.cbData);
        LocalFree(Out.pbData);
    }
#endif

    /** A `.ytmc` v1 file (pre-M6: no video id in the AAD), built independently of EncryptedFile. */
    void WriteV1File(const std::filesystem::path& Path, const AesGcm& Cipher, const std::vector<std::uint8_t>& Plain) {
        constexpr std::uint32_t Chunk = 64 * 1024;
        std::vector<std::uint8_t> Header(EncryptedFile::HeaderBytes, 0);
        std::memcpy(Header.data(), "YTMC", 4);
        Header[4] = 1;
        for (int I = 0; I < 4; ++I) { Header[8 + I] = static_cast<std::uint8_t>(Chunk >> (8 * I)); }
        for (int I = 0; I < 8; ++I) { Header[12 + I] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(Plain.size()) >> (8 * I)); }
        for (int I = 0; I < 8; ++I) { Header[20 + I] = static_cast<std::uint8_t>(0xA0 + I); }
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out.write(reinterpret_cast<const char*>(Header.data()), static_cast<std::streamsize>(Header.size()));
        const std::size_t Chunks = (Plain.size() + Chunk - 1) / Chunk;
        for (std::size_t C = 0; C < Chunks; ++C) {
            std::vector<std::uint8_t> Nonce(Header.begin() + 20, Header.end());
            Nonce.insert(Nonce.end(), {0, 0, static_cast<std::uint8_t>(C >> 8), static_cast<std::uint8_t>(C)});
            std::vector<std::uint8_t> Aad(Header);
            Aad.insert(Aad.end(), {0, 0, static_cast<std::uint8_t>(C >> 8), static_cast<std::uint8_t>(C), static_cast<std::uint8_t>(C + 1 == Chunks ? 1 : 0)});
            const std::size_t Begin = C * Chunk;
            const std::size_t Length = std::min<std::size_t>(Chunk, Plain.size() - Begin);
            auto Sealed = Cipher.Seal(Nonce, Aad, std::span(Plain).subspan(Begin, Length));
            ASSERT_TRUE(Sealed);
            Out.write(reinterpret_cast<const char*>(Sealed->data()), static_cast<std::streamsize>(Sealed->size()));
        }
    }

    /** A v1 inventory: bare JSON array sealed with an empty AAD. */
    [[maybe_unused]] void WriteV1Inventory(const std::filesystem::path& Path, const AesGcm& Cipher, const nlohmann::json& Rows) {
        const std::vector<std::uint8_t> Nonce(12, 0x5A);
        const std::string Text = Rows.dump();
        auto Sealed = Cipher.Seal(Nonce, {}, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
        ASSERT_TRUE(Sealed);
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out.write(reinterpret_cast<const char*>(Nonce.data()), 12);
        Out.write(reinterpret_cast<const char*>(Sealed->data()), static_cast<std::streamsize>(Sealed->size()));
    }

    [[maybe_unused]] std::string LegacyName(const std::string& Id) { return Hash::ToHex(Hash::Sha256(Id)) + ".ytmc"; }
} // namespace

TEST(EncryptedFile, FileIsBoundToItsIdAndV1NeedsExplicitOptIn) {
    const auto Dir = Fresh("bound");
    const auto Cipher = std::make_shared<const AesGcm>(TestCipher());
    const auto Plain = Pattern(70'000);
    ASSERT_TRUE(EncryptedFile::Write(Dir / "a.ytmc", *Cipher, "trackA", Plain));
    std::vector<std::uint8_t> Out(Plain.size());
    EXPECT_FALSE(EncryptedByteSource::Open(Dir / "a.ytmc", Cipher, "trackB")) << "opened under another id: chunk 0's tag must fail";
    auto Right = EncryptedByteSource::Open(Dir / "a.ytmc", Cipher, "trackA");
    ASSERT_TRUE(Right);
    ASSERT_TRUE((*Right)->ReadAt(0, std::as_writable_bytes(std::span(Out))));
    EXPECT_EQ(Out, Plain);

    WriteV1File(Dir / "old.ytmc", *Cipher, Plain);
    EXPECT_FALSE(EncryptedByteSource::Open(Dir / "old.ytmc", Cipher, "x")) << "v1 is refused by default";
    auto Legacy = EncryptedByteSource::Open(Dir / "old.ytmc", Cipher, "x", true);
    ASSERT_TRUE(Legacy);
    ASSERT_TRUE((*Legacy)->ReadAt(0, std::as_writable_bytes(std::span(Out))));
    EXPECT_EQ(Out, Plain);
    EXPECT_FALSE(EncryptedFile::Write(Dir / "e.ytmc", *Cipher, "", Plain)) << "an empty id binds nothing";
}

TEST(AudioCacheManager, SwappedOrRenamedFileFailsAuthentication) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("swap-manager");
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 10'000'000);
    ASSERT_TRUE(Cache);
    const auto A = Pattern(50'000);
    auto B = Pattern(60'000);
    B[0] ^= 0xFF;
    ASSERT_TRUE((*Cache)->Store("trackAAAAAA", A, 140));
    ASSERT_TRUE((*Cache)->Store("trackBBBBBB", B, 140));
    const auto PathA = (*Cache)->GetFilePath("trackAAAAAA");
    const auto PathB = (*Cache)->GetFilePath("trackBBBBBB");
    ASSERT_TRUE(PathA && PathB);
    ASSERT_TRUE(std::filesystem::exists(*PathA));
    EXPECT_NE(PathA->stem().string(), Hash::ToHex(Hash::Sha256("trackAAAAAA")));

    // Attacker with file access copies B's ciphertext over A's name.
    std::filesystem::copy_file(*PathB, *PathA, std::filesystem::copy_options::overwrite_existing);
    EXPECT_TRUE(ReadTrack(**Cache, "trackAAAAAA").empty()) << "swapped file must not decrypt as A";
    EXPECT_FALSE((*Cache)->IsCached("trackAAAAAA")) << "the tampered entry is dropped";
    EXPECT_EQ(ReadTrack(**Cache, "trackBBBBBB"), B) << "B itself is untouched";
}

#if defined(_WIN32) // the v1 key file is a bare DPAPI blob
TEST(AudioCacheManager, LegacyV1CacheMigratesPinnedAndDropsTheRest) {
    const auto Dir = Fresh("legacy");
    const auto Audio = Dir / "audio";
    std::filesystem::create_directories(Audio);
    WriteTestKey(Dir / "key.bin");
    const AesGcm Cipher = TestCipher();
    const auto Pinned = Pattern(150'000);
    const auto Plain = Pattern(40'000);
    WriteV1File(Audio / LegacyName("pinnedVid01"), Cipher, Pinned);
    WriteV1File(Audio / LegacyName("plainVid002"), Cipher, Plain);
    WriteV1File(Audio / "0123456789abcdef.ytmc", Cipher, Plain); // not in the inventory: unmappable
    WriteV1Inventory(Audio / "inventory.bin", Cipher,
                     nlohmann::json::array({{{"v", "pinnedVid01"}, {"b", 150'000}, {"t", 1}, {"p", true}, {"i", 141}},
                                            {{"v", "plainVid002"}, {"b", 40'000}, {"t", 2}, {"p", false}, {"i", 140}}}));

    auto Cache = AudioCacheManager::Create(Audio, Dir / "key.bin", 10'000'000);
    ASSERT_TRUE(Cache) << Cache.error().ToString();
    ASSERT_TRUE((*Cache)->IsCached("pinnedVid01")) << "pinned offline download survives the format change";
    EXPECT_TRUE((*Cache)->GetInventory().at(0).bPinned);
    EXPECT_EQ((*Cache)->GetInventory().at(0).Itag, 141);
    EXPECT_FALSE((*Cache)->IsCached("plainVid002")) << "plain cache is just re-fetched";
    EXPECT_EQ(ReadTrack(**Cache, "pinnedVid01"), Pinned);

    std::vector<std::string> Names;
    for (const auto& Item : std::filesystem::directory_iterator(Audio)) { Names.push_back(Item.path().filename().string()); }
    std::ranges::sort(Names);
    const auto NewPath = (*Cache)->GetFilePath("pinnedVid01");
    ASSERT_TRUE(NewPath);
    std::vector<std::string> Expected = {"inventory.bin", NewPath->filename().string()};
    std::ranges::sort(Expected);
    EXPECT_EQ(Names, Expected) << "old-named, unmapped and dropped files are all gone";

    // Second start: already v2, nothing changes.
    Cache->reset();
    auto Again = AudioCacheManager::Create(Audio, Dir / "key.bin", 10'000'000);
    ASSERT_TRUE(Again);
    EXPECT_EQ(ReadTrack(**Again, "pinnedVid01"), Pinned);
}
#endif

TEST(AudioCacheManager, StartupSweepsOrphansAndEvictsToTheLimit) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    const auto Dir = Fresh("sweep");
    const auto Audio = Dir / "audio";
    {
        auto Cache = AudioCacheManager::Create(Audio, Dir / "key.bin", 10'000'000);
        ASSERT_TRUE(Cache);
        ASSERT_TRUE((*Cache)->Store("first000001", Pattern(100'000), 140));
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        ASSERT_TRUE((*Cache)->Store("second00002", Pattern(100'000), 140));
    }
    std::ofstream(Audio / "orphan.ytmc") << "crash leftover";
    std::ofstream(Audio / "abc.ytmc.tmp") << "half written";
    std::ofstream(Audio / "inventory.bin.tmp") << "half written";
    std::ofstream(Audio / "keep-me.txt") << "not ours to delete";

    auto Cache = AudioCacheManager::Create(Audio, Dir / "key.bin", 150'000); // limit lowered while closed
    ASSERT_TRUE(Cache);
    EXPECT_FALSE(std::filesystem::exists(Audio / "orphan.ytmc"));
    EXPECT_FALSE(std::filesystem::exists(Audio / "abc.ytmc.tmp"));
    EXPECT_FALSE(std::filesystem::exists(Audio / "inventory.bin.tmp"));
    EXPECT_TRUE(std::filesystem::exists(Audio / "keep-me.txt"));
    EXPECT_FALSE((*Cache)->IsCached("first000001")) << "evicted at startup (oldest)";
    EXPECT_TRUE((*Cache)->IsCached("second00002"));
    EXPECT_LE((*Cache)->GetTotalBytes(), 150'000u);
    EXPECT_FALSE(std::filesystem::exists(Dir / "key.bin.tmp")) << "key written atomically, no temp left";
}
