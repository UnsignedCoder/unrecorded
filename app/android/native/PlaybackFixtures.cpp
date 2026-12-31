// Debug-build playback fixtures (ADR-0334): see PlaybackFixtures.h.

#include "app/android/native/PlaybackFixtures.h"

#include <android/log.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <system_error>

#if YTM_PLAYBACK_FIXTURES
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/ThumbnailCache.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "tests/engine/Audio/AndroidAacEncode.h"
#include "tests/engine/Audio/Mp4TestFile.h"
#endif

namespace unsignedhx::android::fixtures {
namespace {

constexpr const char* Tag = "ytm.fixtures";
constexpr const char* MarkerName = "debug-fixtures";

struct FixtureSpec {
    const char* VideoId;
    const char* Title;
    double LeftHz;
    double RightHz;
    std::array<std::uint8_t, 3> Rgb;
};

// 11-character ids that YouTube never hands out with this prefix in a real queue; the engine
// only ever finds them in the cache (it runs offline in fixture mode).
constexpr FixtureSpec Specs[] = {
    {"ytmFixture1", "Fixture tone A (440 Hz)", 440.0, 440.0, {200, 60, 60}},
    {"ytmFixture2", "Fixture tone B (550 Hz)", 550.0, 550.0, {60, 160, 60}},
    {"ytmFixture3", "Fixture tone C (660 Hz)", 660.0, 660.0, {60, 90, 200}},
};
constexpr int FixtureSeconds = 45;
/** The size PlaybackService asks the thumbnail cache for (EngineSession.ARTWORK_PX). */
constexpr int ArtworkPx = 512;

std::string ArtworkUrl(const int Index) {
    // An allowlisted host (ThumbnailCache::IsAllowedHost), so the real path runs; the bytes are
    // seeded on disk under the sized URL's name, so nothing is ever fetched.
    return "https://lh3.googleusercontent.com/ytm-fixture-" + std::to_string(Index + 1) + "=w120-h120-l90-rj";
}

std::filesystem::path Marker(const std::string& FilesDir) { return std::filesystem::path(FilesDir) / MarkerName; }

} // namespace

std::vector<Track> Tracks() {
    std::vector<Track> Out;
    int Index = 0;
    for (const FixtureSpec& Spec : Specs) {
        Track T;
        T.VideoId = Spec.VideoId;
        T.Title = Spec.Title;
        T.Artists = {{"", "Unrecorded test"}};
        T.Album = {"", "Emulator fixtures"};
        T.DurationSeconds = FixtureSeconds;
        T.ThumbnailUrl = ArtworkUrl(Index++);
        Out.push_back(std::move(T));
    }
    return Out;
}

#if YTM_PLAYBACK_FIXTURES

namespace {

/** A solid 64x64 24-bit BMP (BitmapFactory decodes BMP; no image encoder needed). */
std::string SolidBmp(const std::array<std::uint8_t, 3>& Rgb) {
    constexpr std::uint32_t Side = 64;
    constexpr std::uint32_t RowBytes = Side * 3; // 192, already a multiple of 4
    constexpr std::uint32_t PixelBytes = RowBytes * Side;
    constexpr std::uint32_t FileBytes = 14 + 40 + PixelBytes;
    std::string Out;
    Out.reserve(FileBytes);
    const auto U16 = [&Out](const std::uint32_t V) {
        Out.push_back(static_cast<char>(V & 0xff));
        Out.push_back(static_cast<char>((V >> 8) & 0xff));
    };
    const auto U32 = [&U16](const std::uint32_t V) {
        U16(V & 0xffff);
        U16(V >> 16);
    };
    Out += "BM";
    U32(FileBytes);
    U32(0);
    U32(14 + 40);
    U32(40);
    U32(Side);
    U32(Side);
    U16(1);
    U16(24);
    U32(0);
    U32(PixelBytes);
    U32(2835);
    U32(2835);
    U32(0);
    U32(0);
    for (std::uint32_t I = 0; I < Side * Side; ++I) {
        Out.push_back(static_cast<char>(Rgb[2])); // BGR
        Out.push_back(static_cast<char>(Rgb[1]));
        Out.push_back(static_cast<char>(Rgb[0]));
    }
    return Out;
}

Result<void> SeedArtwork() {
    const std::filesystem::path Dir = Paths::GetCacheDir() / "thumbnails"; // Engine.cpp's ThumbnailCache folder
    std::error_code Ec;
    std::filesystem::create_directories(Dir, Ec);
    int Index = 0;
    for (const FixtureSpec& Spec : Specs) {
        const std::string Sized = ThumbnailCache::SizedUrl(ArtworkUrl(Index++), ArtworkPx);
        const std::filesystem::path File = Dir / (Hash::ToHex(Hash::Sha256(Sized)) + ".img");
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        const std::string Bytes = SolidBmp(Spec.Rgb);
        Out.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
        if (!Out) return MakeError(ErrorCode::IoError, "could not write the fixture artwork");
    }
    return {};
}

Result<void> SeedAudio(std::shared_ptr<IAndroidHost> Host) {
    // The cache key is sealed by the Keystore through the process host (ADR-0287); the engine
    // sets the same host when it starts.
    KeystoreEnvelope::SetProcessHost(std::move(Host));
    Result<std::unique_ptr<AudioCacheManager>> Cache =
        AudioCacheManager::Create(Paths::GetAudioCacheDir(), Paths::GetNoBackupDir() / "audio_cache_key.bin", 2ull * 1024 * 1024 * 1024);
    if (!Cache) return std::unexpected(Cache.error());
    for (const FixtureSpec& Spec : Specs) {
        if ((*Cache)->IsCached(Spec.VideoId)) continue;
        Testing::AacTone Tone = Testing::EncodeSineAac(FixtureSeconds + 0.5, Spec.LeftHz, Spec.RightHz, false, 6000.0);
        if (Tone.Frames.empty()) return MakeError(ErrorCode::DeviceError, "the platform AAC encoder made no frames");
        Testing::Mp4::Spec S;
        S.Fragments = static_cast<int>(std::max<std::size_t>(1, (Tone.Frames.size() + 42) / 43));
        S.Frames = std::move(Tone.Frames);
        S.bWithEdts = true;
        S.EditMediaTime = 2048;
        const Testing::Mp4::ByteVec File = Testing::Mp4::MakeFragmented(S);
        if (Result<void> Stored = (*Cache)->Store(Spec.VideoId, File, 140); !Stored) return Stored;
        if (Result<void> Pinned = (*Cache)->SetPinned(Spec.VideoId, true); !Pinned) return Pinned;
        __android_log_print(ANDROID_LOG_INFO, Tag, "sealed %s (%zu bytes)", Spec.VideoId, File.size());
    }
    return {};
}

/** Offline, with a proxy nobody listens on: a request that slipped through could not leave the device. */
class OfflineHost final : public IAndroidHost {
public:
    explicit OfflineHost(std::shared_ptr<IAndroidHost> InInner) : Inner(std::move(InInner)) {}
    Result<HostSealed> Seal(std::string_view KeyAlias, std::span<const std::uint8_t> Plaintext, std::span<const std::uint8_t> Aad) override {
        return Inner->Seal(KeyAlias, Plaintext, Aad);
    }
    Result<std::vector<std::uint8_t>> Open(std::string_view KeyAlias, std::span<const std::uint8_t> Iv, std::span<const std::uint8_t> CiphertextWithTag,
                                           std::span<const std::uint8_t> Aad) override {
        return Inner->Open(KeyAlias, Iv, CiphertextWithTag, Aad);
    }
    Result<void> DeleteKey(std::string_view KeyAlias) override { return Inner->DeleteKey(KeyAlias); }
    HostNetworkState CurrentNetwork() override { return {.bOnline = false, .bValidated = false, .bUnmetered = false, .bDataSaver = false}; }
    void SetNetworkListener(NetworkListener) override {} // never online
    std::optional<HostProxy> DefaultProxy() override { return HostProxy{.Host = "127.0.0.1", .Port = 9, .Exclusions = {}, .bPacOnly = false}; }
    Result<std::vector<std::vector<std::uint8_t>>> SystemCaRoots() override { return Inner->SystemCaRoots(); }
    Result<void> AttachJsBox(std::string_view Instance, int SocketFd) override { return Inner->AttachJsBox(Instance, SocketFd); }
    void DetachJsBox(std::string_view Instance) override { Inner->DetachJsBox(Instance); }
    std::vector<HostExitReason> RecentExitReasons() override { return Inner->RecentExitReasons(); }

private:
    std::shared_ptr<IAndroidHost> Inner;
};

} // namespace

bool Available() { return true; }

bool IsEnabled(const std::string& FilesDir) {
    std::error_code Ec;
    return std::filesystem::exists(Marker(FilesDir), Ec);
}

Result<void> Seed(const std::string& FilesDir, std::shared_ptr<IAndroidHost> Host) {
    if (!Host) return MakeError(ErrorCode::InvalidState, "no AndroidHost");
    if (Result<void> Audio = SeedAudio(std::move(Host)); !Audio) return Audio;
    if (Result<void> Art = SeedArtwork(); !Art) return Art;
    std::ofstream Out(Marker(FilesDir), std::ios::trunc);
    Out << "fixture mode (debug builds only, ADR-0334): the engine runs offline with local test tracks\n";
    if (!Out) return MakeError(ErrorCode::IoError, "could not write the fixture marker");
    __android_log_print(ANDROID_LOG_INFO, Tag, "fixture mode on");
    return {};
}

std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner) { return std::make_shared<OfflineHost>(std::move(Inner)); }

#else // release: no fixtures

bool Available() { return false; }
bool IsEnabled(const std::string&) { return false; }
Result<void> Seed(const std::string&, std::shared_ptr<IAndroidHost>) { return MakeError(ErrorCode::InvalidState, "no fixtures in release builds"); }
std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner) { return Inner; }

#endif

} // namespace unsignedhx::android::fixtures
