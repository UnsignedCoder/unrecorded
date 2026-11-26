#include <gtest/gtest.h>

#include <fstream>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/EncryptedFile.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"
#include "../Audio/AacTestFile.h"

using namespace unsignedhx;

namespace {
    std::vector<std::uint8_t> FromHex(const std::string& Hex) {
        std::vector<std::uint8_t> Out;
        for (std::size_t I = 0; I + 1 < Hex.size(); I += 2) {
            Out.push_back(static_cast<std::uint8_t>(std::stoi(Hex.substr(I, 2), nullptr, 16)));
        }
        return Out;
    }

    std::filesystem::path Fresh(const char* Name) {
        const auto Dir = std::filesystem::temp_directory_path() / "ytm-cache-tests" / Name;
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

TEST(AesGcm, NistTestVector256) {
    // GCM spec test case 14: K = 0^256, IV = 0^96, P = 0^128.
    auto Cipher = AesGcm::Create(std::vector<std::uint8_t>(32, 0));
    ASSERT_TRUE(Cipher);
    const std::vector<std::uint8_t> Nonce(12, 0), Plain(16, 0);
    auto Sealed = Cipher->Seal(Nonce, {}, Plain);
    ASSERT_TRUE(Sealed);
    EXPECT_EQ(Hash::ToHex(*Sealed), "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919");
    auto Opened = Cipher->Open(Nonce, {}, *Sealed);
    ASSERT_TRUE(Opened);
    EXPECT_EQ(*Opened, Plain);
}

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

TEST(EncryptedFile, RandomAccessReadsAndNoPlaintextOnDisk) {
    const auto Dir = Fresh("random");
    const auto Path = Dir / "x.ytmc";
    const auto Cipher = std::make_shared<const AesGcm>(TestCipher());
    std::vector<std::uint8_t> Plain = Pattern(300'000);
    const std::string Marker = "THIS-IS-PLAINTEXT-MARKER";
    std::copy(Marker.begin(), Marker.end(), Plain.begin() + 1000);
    ASSERT_TRUE(EncryptedFile::Write(Path, *Cipher, Plain, 64 * 1024));
    EXPECT_EQ(ReadText(Path).find(Marker), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(Dir / "x.ytmc.tmp"));

    auto Source = EncryptedByteSource::Open(Path, Cipher);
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
    auto MakeFile = [&](const char* Name) { const auto P = Dir / Name; EXPECT_TRUE(EncryptedFile::Write(P, *Cipher, Plain, 64 * 1024)); return P; };
    auto ReadAll = [&](const std::filesystem::path& P) {
        auto S = EncryptedByteSource::Open(P, Cipher);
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
    }
    EXPECT_EQ(ReadText(Dir / "audio" / "inventory.bin").find("dQw4w9WgXcQ"), std::string::npos);

    // Decrypt-on-read straight into the decoder.
    auto Source = (*Cache)->Open("dQw4w9WgXcQ");
    ASSERT_TRUE(Source);
    auto Decoder = CreateMediaFoundationDecoder(*Source);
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
    const auto Dir = Fresh("evict");
    auto Cache = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 250'000);
    ASSERT_TRUE(Cache);
    const auto Data = Pattern(100'000);
    ASSERT_TRUE((*Cache)->Store("pinnedAAAAA", Data, 140));
    ASSERT_TRUE((*Cache)->SetPinned("pinnedAAAAA", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ASSERT_TRUE((*Cache)->Store("oldBBBBBBBB", Data, 140));
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    ASSERT_TRUE((*Cache)->Store("newCCCCCCCC", Data, 140)); // 300k > 250k: evict the oldest unpinned
    EXPECT_TRUE((*Cache)->IsCached("pinnedAAAAA")) << "pinned is never evicted, even though oldest";
    EXPECT_FALSE((*Cache)->IsCached("oldBBBBBBBB"));
    EXPECT_TRUE((*Cache)->IsCached("newCCCCCCCC"));
    EXPECT_LE((*Cache)->GetTotalBytes(), 250'000u);
    ASSERT_TRUE((*Cache)->Clear(false));
    EXPECT_TRUE((*Cache)->IsCached("pinnedAAAAA"));
    EXPECT_EQ((*Cache)->GetInventory().size(), 1u);
}

TEST(AudioCacheManager, LostKeyWipesUnreadableCache) {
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
