// Debug-build playback fixtures (ADR-0334): see PlaybackFixtures.h.

#include "app/android/native/PlaybackFixtures.h"

#include <android/log.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>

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
/** Long enough that two encrypted records are on disk well before a download ends. */
constexpr int DownloadSeconds = 90;
constexpr FixtureSpec DownloadSpecs[] = {
    {"ytmDownlod1", "Download tone A (330 Hz)", 330.0, 330.0, {200, 140, 40}},
    {"ytmDownlod2", "Download tone B (392 Hz)", 392.0, 392.0, {140, 60, 180}},
    {"ytmDownlod3", "Download tone C (494 Hz)", 494.0, 494.0, {40, 170, 170}},
};
/** In the marker: this process runs the download fixtures. */
constexpr const char* DownloadsWord = "downloads";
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

std::vector<Track> DownloadTracks() {
    std::vector<Track> Out;
    for (const FixtureSpec& Spec : DownloadSpecs) {
        Track T;
        T.VideoId = Spec.VideoId;
        T.Title = Spec.Title;
        T.Artists = {{"", "Unrecorded test"}};
        T.DurationSeconds = DownloadSeconds;
        Out.push_back(std::move(T));
    }
    return Out;
}

#if YTM_PLAYBACK_FIXTURES

namespace {

/** A tone as a fragmented M4A, like YouTube's audio files; empty if the encoder failed. */
Testing::Mp4::ByteVec MakeTone(const FixtureSpec& Spec, const int Seconds) {
    Testing::AacTone Tone = Testing::EncodeSineAac(Seconds + 0.5, Spec.LeftHz, Spec.RightHz, false, 6000.0);
    if (Tone.Frames.empty()) return {};
    Testing::Mp4::Spec S;
    S.Fragments = static_cast<int>(std::max<std::size_t>(1, (Tone.Frames.size() + 42) / 43));
    S.Frames = std::move(Tone.Frames);
    S.bWithEdts = true;
    S.EditMediaTime = 2048;
    return Testing::Mp4::MakeFragmented(S);
}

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
        const Testing::Mp4::ByteVec File = MakeTone(Spec, FixtureSeconds);
        if (File.empty()) return MakeError(ErrorCode::DeviceError, "the platform AAC encoder made no frames");
        if (Result<void> Stored = (*Cache)->Store(Spec.VideoId, File, 140); !Stored) return Stored;
        if (Result<void> Pinned = (*Cache)->SetPinned(Spec.VideoId, true); !Pinned) return Pinned;
        __android_log_print(ANDROID_LOG_INFO, Tag, "sealed %s (%zu bytes)", Spec.VideoId, File.size());
    }
    return {};
}

/** Offline, with a proxy nobody listens on: a request that slipped through could not leave the device. */
class OfflineHost : public IAndroidHost {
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

protected:
    std::shared_ptr<IAndroidHost> Inner;
};

/** The real network state, the same dead proxy: the engine thinks it is online and still reaches nobody. */
class DeadProxyHost final : public OfflineHost {
public:
    using OfflineHost::OfflineHost;
    HostNetworkState CurrentNetwork() override { return Inner->CurrentNetwork(); }
    void SetNetworkListener(NetworkListener Listener) override { Inner->SetNetworkListener(std::move(Listener)); }
};

/** One fixture download: bytes in memory behind a slow link that is as online as the device. */
Result<DownloadSource> OpenTone(const std::shared_ptr<IAndroidHost>& Host, const std::string& VideoId, const std::stop_token& Token) {
    const auto Spec = std::ranges::find(DownloadSpecs, VideoId, [](const FixtureSpec& S) { return std::string(S.VideoId); });
    if (Spec == std::end(DownloadSpecs)) return MakeError(ErrorCode::NotFound, "no such fixture");
    if (!Host->CurrentNetwork().bOnline) return MakeError(ErrorCode::NetworkUnavailable, "offline");
    // Kept in the cache folder, so a later process offers exactly the same bytes (the encoder needn't be deterministic).
    const std::filesystem::path File = Paths::GetCacheDir() / (VideoId + ".m4a");
    std::error_code Ec;
    if (!std::filesystem::exists(File, Ec)) {
        const Testing::Mp4::ByteVec Made = MakeTone(*Spec, DownloadSeconds);
        if (Made.empty()) return MakeError(ErrorCode::DeviceError, "the platform AAC encoder made no frames");
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        Out.write(reinterpret_cast<const char*>(Made.data()), static_cast<std::streamsize>(Made.size()));
        if (!Out) return MakeError(ErrorCode::IoError, "could not write the fixture track");
    }
    const std::uint64_t Size = std::filesystem::file_size(File, Ec);
    __android_log_print(ANDROID_LOG_INFO, Tag, "download source %s opened (%llu bytes)", VideoId.c_str(), static_cast<unsigned long long>(Size));
    DownloadSource Source;
    Source.Id = {.Itag = 140, .TotalBytes = Size, .Version = "fixture-1"};
    // 64 KB in 0.65 s; the last track takes about a minute, so there is time to find Cancel.
    const int Steps = VideoId == std::rbegin(DownloadSpecs)->VideoId ? 65 : 13;
    Source.Read = [Host, File, VideoId, Token, Size, Steps](const std::uint64_t Offset, const std::span<std::byte> Out) -> Result<std::size_t> {
        if (Offset >= Size) return std::size_t{0};
        const std::size_t Want = static_cast<std::size_t>(std::min<std::uint64_t>(std::min<std::size_t>(Out.size(), 64 * 1024), Size - Offset));
        for (int Step = 0; Step < Steps; ++Step) {
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            if (Token.stop_requested()) return MakeError(ErrorCode::Cancelled, "cancelled");
        }
        if (!Host->CurrentNetwork().bOnline) return MakeError(ErrorCode::NetworkUnavailable, "connection lost");
        std::ifstream In(File, std::ios::binary);
        In.seekg(static_cast<std::streamoff>(Offset));
        In.read(reinterpret_cast<char*>(Out.data()), static_cast<std::streamsize>(Want));
        if (!In) return MakeError(ErrorCode::IoError, "fixture read failed");
        __android_log_print(ANDROID_LOG_INFO, Tag, "download source %s read %zu at %llu", VideoId.c_str(), Want, static_cast<unsigned long long>(Offset));
        return Want;
    };
    return Source;
}

/** The marker asks for the download fixtures. */
bool DownloadsOn() {
    std::ifstream In(Marker(Paths::GetDataDir().string()));
    std::string Word;
    In >> Word;
    return Word == DownloadsWord;
}

} // namespace

bool Available() { return true; }

bool IsEnabled(const std::string& FilesDir) {
    std::error_code Ec;
    return std::filesystem::exists(Marker(FilesDir), Ec);
}

Result<void> Seed(const std::string& FilesDir, std::shared_ptr<IAndroidHost> Host, const bool bDownloads) {
    if (!Host) return MakeError(ErrorCode::InvalidState, "no AndroidHost");
    if (bDownloads) {
        std::ofstream Out(Marker(FilesDir), std::ios::trunc);
        Out << DownloadsWord << " fixture mode (debug builds only): downloads come from a local source\n";
        if (!Out) return MakeError(ErrorCode::IoError, "could not write the fixture marker");
        __android_log_print(ANDROID_LOG_INFO, Tag, "download fixtures on");
        return {};
    }
    if (Result<void> Audio = SeedAudio(std::move(Host)); !Audio) return Audio;
    if (Result<void> Art = SeedArtwork(); !Art) return Art;
    std::ofstream Out(Marker(FilesDir), std::ios::trunc);
    Out << "fixture mode (debug builds only, ADR-0334): the engine runs offline with local test tracks\n";
    if (!Out) return MakeError(ErrorCode::IoError, "could not write the fixture marker");
    __android_log_print(ANDROID_LOG_INFO, Tag, "fixture mode on");
    return {};
}

std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner) { return std::make_shared<OfflineHost>(std::move(Inner)); }

std::shared_ptr<IAndroidHost> WrapDeadProxy(std::shared_ptr<IAndroidHost> Inner) { return std::make_shared<DeadProxyHost>(std::move(Inner)); }

OfflineDownloader::OpenFn DownloadOpener(std::shared_ptr<IAndroidHost> Host) {
    if (!DownloadsOn()) return {};
    return [Host = std::move(Host)](const std::string& VideoId, const std::stop_token& Token) { return OpenTone(Host, VideoId, Token); };
}

#else // release: no fixtures

bool Available() { return false; }
bool IsEnabled(const std::string&) { return false; }
Result<void> Seed(const std::string&, std::shared_ptr<IAndroidHost>, bool) { return MakeError(ErrorCode::InvalidState, "no fixtures in release builds"); }
std::shared_ptr<IAndroidHost> WrapOffline(std::shared_ptr<IAndroidHost> Inner) { return Inner; }
std::shared_ptr<IAndroidHost> WrapDeadProxy(std::shared_ptr<IAndroidHost> Inner) { return Inner; }
OfflineDownloader::OpenFn DownloadOpener(std::shared_ptr<IAndroidHost>) { return {}; }

#endif

} // namespace unsignedhx::android::fixtures
