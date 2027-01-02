#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Cache/PartialDownload.h"
#include "tests/common/FakeDownloadSource.h"
#include "tests/common/SecretStorage.h"
#include "tests/common/TestTempDir.h"

// Resumable downloads and the saved queue (Engine API v24, ADR-0354): partial files, what makes a
// resume start over, retries, cancel, remove all, and a restart in the middle. No network.

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    constexpr std::size_t Record = PartialDownload::RecordBytes;

    std::filesystem::path Fresh(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-download-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    std::vector<std::uint8_t> Pattern(const std::size_t N, const std::uint32_t Seed = 7919) {
        std::vector<std::uint8_t> V(N);
        for (std::size_t I = 0; I < N; ++I) {
            V[I] = static_cast<std::uint8_t>((I * Seed) >> 5);
        }
        return V;
    }

    std::size_t CountFiles(const std::filesystem::path& Dir, const char* Extension) {
        std::size_t N = 0;
        for (const auto& Item : std::filesystem::directory_iterator(Dir)) {
            N += Item.path().extension() == Extension ? 1 : 0;
        }
        return N;
    }

    std::shared_ptr<const AesGcm> TestCipher() {
        return std::make_shared<const AesGcm>(std::move(*AesGcm::Create(std::vector<std::uint8_t>(32, 0x42))));
    }

    /** A track whose server can fail after some bytes, and that records which offsets were read. */
    struct FakeTrack {
        std::vector<std::uint8_t> Bytes;
        int Itag = 140;
        std::string Version = "v1";
        /** Reads at or past this offset fail with a network error; max = never. */
        std::atomic<std::uint64_t> FailAt{UINT64_MAX};
        /** Reads at or past this offset block until the token stops. */
        std::atomic<std::uint64_t> BlockAt{UINT64_MAX};
        std::atomic<int> Opens{0};
        std::mutex Mutex;
        std::vector<std::uint64_t> Offsets;

        OfflineDownloader::OpenFn Opener() {
            return [this](const std::string&, const std::stop_token& Token) -> Result<DownloadSource> {
                ++Opens;
                DownloadSource Source = Testing::SourceOf(Bytes, Itag, Version);
                Source.Read = [this, Token, Inner = Source.Read](const std::uint64_t Offset, const std::span<std::byte> Out) -> Result<std::size_t> {
                    {
                        std::scoped_lock Lock(Mutex);
                        Offsets.push_back(Offset);
                    }
                    while (Offset >= BlockAt.load()) {
                        if (Token.stop_requested()) {
                            return MakeError(ErrorCode::Cancelled, "cancelled");
                        }
                        std::this_thread::sleep_for(2ms);
                    }
                    if (Offset >= FailAt.load()) {
                        return MakeError(ErrorCode::NetworkUnavailable, "connection lost");
                    }
                    return Inner(Offset, Out);
                };
                return Source;
            };
        }
        std::vector<std::uint64_t> TakeOffsets() {
            std::scoped_lock Lock(Mutex);
            return std::exchange(Offsets, {});
        }
    };

    OfflineDownloader::Options NoRetry() { return {.RetryDelays = {}, .ProgressInterval = 0ms}; }

    template <typename P>
    bool WaitUntil(P Predicate, const std::chrono::milliseconds Limit = 10s) {
        const auto Deadline = std::chrono::steady_clock::now() + Limit;
        while (!Predicate() && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(2ms);
        }
        return Predicate();
    }

    std::vector<std::uint8_t> ReadCached(AudioCacheManager& Cache, const std::string& Id) {
        auto Source = Cache.Open(Id);
        if (!Source) {
            return {};
        }
        std::vector<std::uint8_t> Out(static_cast<std::size_t>((*Source)->Size().value_or(0)));
        const auto Got = (*Source)->ReadAt(0, std::as_writable_bytes(std::span(Out)));
        return Got && *Got == Out.size() ? Out : std::vector<std::uint8_t>{};
    }

    /** A cache in its own folder that can be closed and opened again (a restart). */
    struct Disk {
        std::filesystem::path Dir;
        std::unique_ptr<AudioCacheManager> Cache;
        explicit Disk(const char* Name) : Dir(Fresh(Name)) { Reopen(); }
        void Reopen() {
            Cache.reset();
            auto Opened = AudioCacheManager::Create(Dir / "audio", Dir / "key.bin", 64ull * 1024 * 1024);
            if (Opened) {
                Cache = std::move(*Opened);
            }
        }
        std::filesystem::path Audio() const { return Dir / "audio"; }
    };
} // namespace

// --- PartialDownload ---

TEST(PartialDownload, ContinuesTheSameSourceAndStartsOverForAnother) {
    const auto File = Fresh("partial-same") / "a.part";
    const auto Cipher = TestCipher();
    const std::vector<std::uint8_t> Plain = Pattern(3 * Record + 1000);
    const DownloadSourceId Source{.Itag = 140, .TotalBytes = Plain.size(), .Version = "1700000000000000"};
    std::vector<std::uint8_t> Out;
    {
        auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
        ASSERT_TRUE(P) << P.error().ToString();
        EXPECT_EQ((*P)->GetBytes(), 0u);
        EXPECT_FALSE((*P)->Append(std::span(Plain).first(100))) << "only the last record may be short";
        ASSERT_TRUE((*P)->Append(std::span(Plain).first(Record)));
        ASSERT_TRUE((*P)->Append(std::span(Plain).subspan(Record, Record)));
    }
    {
        auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
        ASSERT_TRUE(P);
        EXPECT_EQ((*P)->GetBytes(), 2 * Record);
        ASSERT_EQ(Out.size(), Plain.size());
        EXPECT_TRUE(std::equal(Out.begin(), Out.begin() + 2 * Record, Plain.begin()));
        ASSERT_TRUE((*P)->Append(std::span(Plain).subspan(2 * Record, Record)));
        ASSERT_TRUE((*P)->Append(std::span(Plain).subspan(3 * Record))) << "the short last record";
        EXPECT_EQ((*P)->GetBytes(), Plain.size());
    }
    const auto BytesFor = [&](const DownloadSourceId& Id, const char* Video, const std::shared_ptr<const AesGcm>& Key) {
        const auto Copy = File.parent_path() / "b.part";
        std::filesystem::copy_file(File, Copy, std::filesystem::copy_options::overwrite_existing);
        auto P = PartialDownload::Open(Copy, Key, Video, Id, Out);
        return P ? (*P)->GetBytes() : UINT64_MAX;
    };
    EXPECT_EQ(BytesFor(Source, "videoAAAAAA", Cipher), Plain.size());
    DownloadSourceId Other = Source;
    Other.Itag = 141;
    EXPECT_EQ(BytesFor(Other, "videoAAAAAA", Cipher), 0u) << "another format";
    Other = Source;
    Other.TotalBytes += 1;
    EXPECT_EQ(BytesFor(Other, "videoAAAAAA", Cipher), 0u) << "another size";
    Other = Source;
    Other.Version = "1800000000000000";
    EXPECT_EQ(BytesFor(Other, "videoAAAAAA", Cipher), 0u) << "encoded again since";
    EXPECT_EQ(BytesFor(Source, "videoBBBBBB", Cipher), 0u) << "another track's file";
    EXPECT_EQ(BytesFor(Source, "videoAAAAAA", std::make_shared<const AesGcm>(std::move(*AesGcm::Create(std::vector<std::uint8_t>(32, 1))))), 0u) << "another key";
}

TEST(PartialDownload, DamagedOrTornRecordsAreCutOff) {
    const auto Dir = Fresh("partial-torn");
    const auto Cipher = TestCipher();
    const std::vector<std::uint8_t> Plain = Pattern(4 * Record);
    const DownloadSourceId Source{.Itag = 140, .TotalBytes = Plain.size(), .Version = "v"};
    std::vector<std::uint8_t> Out;
    const auto File = Dir / "a.part";
    {
        auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
        ASSERT_TRUE(P);
        for (std::size_t I = 0; I < 3; ++I) {
            ASSERT_TRUE((*P)->Append(std::span(Plain).subspan(I * Record, Record)));
        }
    }
    const auto Full = std::filesystem::file_size(File);
    // A killed process left half a record: the two before it are kept, and appending continues there.
    std::filesystem::resize_file(File, Full - 1000);
    {
        auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
        ASSERT_TRUE(P);
        EXPECT_EQ((*P)->GetBytes(), 2 * Record);
        ASSERT_TRUE((*P)->Append(std::span(Plain).subspan(2 * Record, Record)));
    }
    EXPECT_EQ(std::filesystem::file_size(File), Full);
    // One flipped bit in the second record: only the first survives.
    {
        std::fstream F(File, std::ios::binary | std::ios::in | std::ios::out);
        const auto At = static_cast<std::streamoff>(Full - 2 * (Record + 28) + 500);
        F.seekg(At);
        char C = 0;
        F.get(C);
        F.seekp(At);
        F.put(static_cast<char>(C ^ 1));
    }
    {
        auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
        ASSERT_TRUE(P);
        EXPECT_EQ((*P)->GetBytes(), Record);
    }
    // Nothing of the track in plain text, and a file that isn't ours is replaced.
    std::ifstream Raw(File, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(Raw), std::istreambuf_iterator<char>()};
    Raw.close();
    EXPECT_EQ(Text.find("videoAAAAAA"), std::string::npos);
    EXPECT_EQ(Text.find("itag"), std::string::npos);
    std::ofstream(File, std::ios::binary | std::ios::trunc) << "not a partial download at all, just text";
    auto P = PartialDownload::Open(File, Cipher, "videoAAAAAA", Source, Out);
    ASSERT_TRUE(P);
    EXPECT_EQ((*P)->GetBytes(), 0u);
}

// --- OfflineDownloader ---

TEST(OfflineDownloader, ALostConnectionResumesFromTheBytesOnDisk) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("resume");
    ASSERT_TRUE(D.Cache);
    FakeTrack T;
    T.Bytes = Pattern(5 * Record + 77);
    T.FailAt = 3 * Record;
    OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, {.RetryDelays = {1ms, 1ms}});
    Downloads.Enqueue({{.VideoId = "lostTrack01", .Title = "Lost"}});
    Downloads.WaitIdle();
    EXPECT_EQ(T.Opens.load(), 3) << "the first try and two retries (the first stored bytes, the retries none)";
    DownloadItem Item = Downloads.GetItem("lostTrack01");
    EXPECT_EQ(Item.State, DownloadState::Failed);
    EXPECT_EQ(Item.Error, "connection lost");
    EXPECT_EQ(Item.Track.Title, "Lost");
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 1u) << "the bytes stay for the next try";

    (void)T.TakeOffsets();
    T.FailAt = UINT64_MAX;
    Downloads.RetryFailed();
    Downloads.WaitIdle();
    const std::vector<std::uint64_t> Offsets = T.TakeOffsets();
    ASSERT_FALSE(Offsets.empty());
    EXPECT_EQ(Offsets.front(), 2 * Record) << "one stored record is checked against the source";
    EXPECT_EQ(Offsets.at(1), 3 * Record) << "and the download continues behind it";
    EXPECT_EQ(Downloads.GetItem("lostTrack01").State, DownloadState::Downloaded);
    EXPECT_EQ(ReadCached(*D.Cache, "lostTrack01"), T.Bytes);
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 0u);
}

TEST(OfflineDownloader, AChangedSourceStartsOver) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    // Two ways to notice: the version differs, or (same version and size) the bytes do.
    for (const bool bSameVersion : {false, true}) {
        Disk D(bSameVersion ? "changed-bytes" : "changed-version");
        ASSERT_TRUE(D.Cache);
        FakeTrack T;
        T.Bytes = Pattern(4 * Record);
        T.FailAt = 2 * Record;
        OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, NoRetry());
        Downloads.Enqueue({{.VideoId = "changed0001"}});
        Downloads.WaitIdle();
        ASSERT_EQ(Downloads.GetItem("changed0001").State, DownloadState::Failed);
        (void)T.TakeOffsets();

        T.Bytes = Pattern(4 * Record, 104729);
        if (!bSameVersion) {
            T.Version = "v2";
        }
        T.FailAt = UINT64_MAX;
        Downloads.Enqueue({{.VideoId = "changed0001"}});
        Downloads.WaitIdle();
        const std::vector<std::uint64_t> Offsets = T.TakeOffsets();
        EXPECT_NE(std::ranges::find(Offsets, 0u), Offsets.end()) << "read from the start again";
        EXPECT_EQ(ReadCached(*D.Cache, "changed0001"), T.Bytes) << "no mix of the two files";
    }
}

TEST(OfflineDownloader, AHoldKeepsTheBytesAndContinuesThere) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("hold");
    ASSERT_TRUE(D.Cache);
    FakeTrack T;
    T.Bytes = Pattern(6 * Record);
    T.BlockAt = 4 * Record;
    OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, NoRetry());
    Downloads.Enqueue({{.VideoId = "heldTrack01"}, {.VideoId = "heldTrack02"}});
    ASSERT_TRUE(WaitUntil([&] { return Downloads.GetItem("heldTrack01").DoneBytes == 4 * Record; }));
    EXPECT_EQ(Downloads.GetItem("heldTrack01").State, DownloadState::Downloading);
    EXPECT_EQ(Downloads.GetItem("heldTrack01").TotalBytes, T.Bytes.size());

    Downloads.SetSuspended(true); // the platform stopped the job
    ASSERT_TRUE(WaitUntil([&] { return Downloads.GetItem("heldTrack01").State == DownloadState::Queued; }));
    DownloadSummary Summary = Downloads.GetSummary();
    EXPECT_TRUE(Summary.bSuspended);
    EXPECT_FALSE(Summary.Batch.bWaitingForNetwork) << "not a Wi-Fi matter";
    EXPECT_EQ(Summary.Pending, 2);
    EXPECT_EQ(Downloads.GetItems().front().Track.VideoId, "heldTrack01") << "first in line again";
    (void)T.TakeOffsets();
    T.BlockAt = UINT64_MAX;
    std::this_thread::sleep_for(30ms);
    EXPECT_TRUE(T.TakeOffsets().empty()) << "nothing is fetched while suspended";

    Downloads.SetSuspended(false);
    Downloads.WaitIdle();
    EXPECT_EQ(T.TakeOffsets().front(), 3 * Record) << "resumed, after checking the last record";
    EXPECT_EQ(ReadCached(*D.Cache, "heldTrack01"), T.Bytes);
    EXPECT_TRUE(Downloads.IsDownloaded("heldTrack02"));
}

TEST(OfflineDownloader, ARestartContinuesTheQueueAndTheRunningTrack) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("restart");
    ASSERT_TRUE(D.Cache);
    FakeTrack T;
    T.Bytes = Pattern(4 * Record);
    T.BlockAt = 2 * Record;
    {
        OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, NoRetry());
        Downloads.Enqueue({{.VideoId = "first000001", .Title = "First", .Artists = "A, B", .Thumbnail = "https://example.com/1.jpg"},
                           {.VideoId = "second00001", .Title = "Second"}});
        ASSERT_TRUE(WaitUntil([&] { return Downloads.GetItem("first000001").DoneBytes == 2 * Record; }));
        Downloads.Persist();
    } // the app goes away in the middle
    (void)T.TakeOffsets();
    D.Reopen();
    ASSERT_TRUE(D.Cache);
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 1u) << "the startup sweep keeps partial files of the queue";
    EXPECT_EQ(D.Cache->GetDownloadQueue().size(), 2u);
    T.BlockAt = UINT64_MAX;
    {
        OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, {.RetryDelays = {}, .bHeld = true});
        const std::vector<DownloadItem> Items = Downloads.GetItems();
        ASSERT_EQ(Items.size(), 2u);
        EXPECT_EQ(Items[0].Track.Title, "First");
        EXPECT_EQ(Items[0].Track.Artists, "A, B");
        EXPECT_EQ(Items[1].Track.VideoId, "second00001");
        std::this_thread::sleep_for(30ms);
        EXPECT_TRUE(T.TakeOffsets().empty()) << "held until the network policy decides";
        Downloads.SetHeld(false);
        Downloads.WaitIdle();
        EXPECT_EQ(T.TakeOffsets().front(), Record) << "resumed";
    }
    EXPECT_TRUE(D.Cache->GetDownloadQueue().empty());
    D.Reopen();
    ASSERT_TRUE(D.Cache);
    EXPECT_EQ(ReadCached(*D.Cache, "first000001"), T.Bytes);
    for (const CacheEntry& Row : D.Cache->GetInventory()) {
        EXPECT_TRUE(Row.bPinned);
        EXPECT_EQ(Row.Title, Row.VideoId == "first000001" ? "First" : "Second") << "the list has its titles offline";
    }
    // The queue and the titles are sealed like the video ids.
    std::ifstream Raw(D.Audio() / "inventory.bin", std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(Raw), std::istreambuf_iterator<char>()};
    EXPECT_EQ(Text.find("First"), std::string::npos);
}

TEST(OfflineDownloader, CancelForgetsTheTrackItsBytesAndTheQueue) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("cancel");
    ASSERT_TRUE(D.Cache);
    FakeTrack T;
    T.Bytes = Pattern(4 * Record);
    std::mutex M;
    std::vector<DownloadState> States;
    OfflineDownloader Downloads(*D.Cache, T.Opener(),
                                {.OnProgress = {}, .OnItem = [&](const std::optional<DownloadItem>& Item) {
                                     if (Item && Item->Track.VideoId == "running0001") {
                                         std::scoped_lock Lock(M);
                                         if (States.empty() || States.back() != Item->State) {
                                             States.push_back(Item->State);
                                         }
                                     }
                                 }},
                                NoRetry());
    Downloads.Enqueue({{.VideoId = "finished001"}});
    Downloads.WaitIdle();
    T.BlockAt = 2 * Record;
    Downloads.Enqueue({{.VideoId = "running0001"}});
    Downloads.Enqueue({{.VideoId = "waiting0001"}, {.VideoId = "waiting0002"}});
    ASSERT_TRUE(WaitUntil([&] { return Downloads.GetItem("running0001").DoneBytes == 2 * Record; }));

    ASSERT_TRUE(Downloads.Unpin({"waiting0001"})) << "one row's cancel";
    EXPECT_EQ(Downloads.GetItem("waiting0001").State, DownloadState::None);
    EXPECT_TRUE(Downloads.IsPending("waiting0002"));
    Downloads.CancelAll(); // the notification's Cancel
    EXPECT_EQ(Downloads.GetSummary().Pending, 0);
    Downloads.WaitIdle();
    ASSERT_TRUE(WaitUntil([&] { return CountFiles(D.Audio(), ".part") == 0; }));
    EXPECT_TRUE(Downloads.GetItems().empty());
    EXPECT_TRUE(D.Cache->GetDownloadQueue().empty());
    EXPECT_TRUE(Downloads.IsDownloaded("finished001")) << "finished downloads are kept";
    ASSERT_TRUE(WaitUntil([&] {
        std::scoped_lock Lock(M);
        return !States.empty() && States.back() == DownloadState::None;
    }));
    EXPECT_EQ(States, (std::vector{DownloadState::Queued, DownloadState::Downloading, DownloadState::None}));

    // Remove all: the finished one goes too, file included.
    EXPECT_EQ(CountFiles(D.Audio(), ".ytmc"), 1u);
    ASSERT_TRUE(Downloads.RemoveAll());
    EXPECT_FALSE(D.Cache->IsCached("finished001"));
    EXPECT_EQ(CountFiles(D.Audio(), ".ytmc"), 0u) << "the storage is free again";

    // The queue still works afterwards.
    T.BlockAt = UINT64_MAX;
    Downloads.Enqueue({{.VideoId = "running0001"}});
    Downloads.WaitIdle();
    EXPECT_TRUE(Downloads.IsDownloaded("running0001"));
}

TEST(OfflineDownloader, FailuresAreRememberedAndStartFreshCounters) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("failed");
    ASSERT_TRUE(D.Cache);
    {
        OfflineDownloader Downloads(
            *D.Cache, [](const std::string&, const std::stop_token&) -> Result<DownloadSource> { return MakeError(ErrorCode::Unplayable, "not available"); }, {},
            {.RetryDelays = {1h}});
        Downloads.Enqueue({{.VideoId = "gone0000001", .Title = "Gone"}});
        Downloads.WaitIdle(); // no retry: another try can't help
    }
    D.Reopen();
    ASSERT_TRUE(D.Cache);
    FakeTrack T;
    T.Bytes = Pattern(1000);
    OfflineDownloader Downloads(*D.Cache, T.Opener(), {}, NoRetry());
    const DownloadItem Item = Downloads.GetItem("gone0000001");
    EXPECT_EQ(Item.State, DownloadState::Failed) << "the row still says so after a restart";
    EXPECT_EQ(Item.Error, "not available");
    EXPECT_EQ(T.Opens.load(), 0) << "and waits for the user";
    EXPECT_EQ(Downloads.GetSummary().Failed, 1);
    Downloads.RetryFailed();
    Downloads.WaitIdle();
    EXPECT_EQ(Downloads.GetItem("gone0000001").State, DownloadState::Downloaded);
}

TEST(OfflineDownloader, ANewKeyDiscardsPartialFiles) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    Disk D("new-key");
    ASSERT_TRUE(D.Cache);
    std::vector<std::uint8_t> Out;
    ASSERT_TRUE(D.Cache->SetDownloadQueue({{.Track = {.VideoId = "keepMe00001"}}}));
    ASSERT_TRUE(D.Cache->OpenPartial("keepMe00001", {.Itag = 140, .TotalBytes = 10, .Version = ""}, Out));
    ASSERT_TRUE(D.Cache->OpenPartial("strayFile01", {.Itag = 140, .TotalBytes = 10, .Version = ""}, Out));
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 2u);
    D.Reopen();
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 1u) << "only the queue's";
    D.Cache.reset();
    std::filesystem::remove(D.Dir / "key.bin");
    D.Reopen();
    ASSERT_TRUE(D.Cache);
    EXPECT_EQ(CountFiles(D.Audio(), ".part"), 0u);
}

// --- Through the engine ---

TEST(OfflineDownloader, EngineRunsDownloadsOnlyWhenThePlatformAllows) {
    YTM_SKIP_WITHOUT_SECRET_STORAGE();
    EngineOptions Options{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false};
    Options.bDownloadsSuspended = true;
    const std::vector<std::uint8_t> Bytes = Pattern(2 * Record);
    Options.DownloadOpener = [&Bytes](const std::string&, const std::stop_token&) -> Result<DownloadSource> { return Testing::SourceOf(Bytes); };
    {
        auto Created = Engine::Create(Options);
        ASSERT_TRUE(Created) << Created.error().ToString();
        Engine& E = **Created;
        std::atomic<int> Items{0};
        auto Sub = E.Events().Subscribe<Events::DownloadItemChanged>([&](const Events::DownloadItemChanged&) { ++Items; });
        E.QueueDownloads({{.VideoId = "engineTrk01", .Title = "Engine"}});
        EXPECT_TRUE(E.IsDownloadPending("engineTrk01"));
        EXPECT_EQ(E.GetDownloadItem("engineTrk01").State, DownloadState::Queued);
        EXPECT_GE(Items.load(), 1);
        std::this_thread::sleep_for(50ms);
        EXPECT_EQ(E.GetDownloadSummary().Pending, 1) << "suspended";
    }
    auto Created = Engine::Create(Options); // the next process: the job starts it
    ASSERT_TRUE(Created) << Created.error().ToString();
    Engine& E = **Created;
    ASSERT_EQ(E.GetDownloadItems().size(), 1u);
    E.SetDownloadsSuspended(false);
    ASSERT_TRUE(WaitUntil([&] { return E.IsDownloaded("engineTrk01"); }));
    const AudioCacheInfo Info = E.GetAudioCacheInfo();
    ASSERT_EQ(Info.Downloads.size(), 1u);
    EXPECT_EQ(Info.Downloads[0].Title, "Engine");

    std::promise<Result<void>> Single;
    E.SetDownloaded("engineTrk02", true, [&](Result<void> R) { Single.set_value(std::move(R)); });
    auto Future = Single.get_future();
    ASSERT_EQ(Future.wait_for(10s), std::future_status::ready);
    EXPECT_TRUE(Future.get()) << "a caller waiting for one track is answered when it is there";

    std::promise<Result<void>> Removed;
    E.RemoveAllDownloads([&](Result<void> R) { Removed.set_value(std::move(R)); });
    auto Gone = Removed.get_future();
    ASSERT_EQ(Gone.wait_for(10s), std::future_status::ready);
    EXPECT_TRUE(Gone.get());
    EXPECT_TRUE(E.GetAudioCacheInfo().Downloads.empty());
}
