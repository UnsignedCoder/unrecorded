#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>

#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/LyricsCache.h"
#include "engine/Public/Lyrics/LyricsOffsetStore.h"
#include "engine/Public/Lyrics/LyricsService.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::Lyrics;

namespace {
    std::filesystem::path FreshDir(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-lyrics-tests") / Name;
        std::filesystem::remove_all(Dir);
        return Dir;
    }

    Document SyncedDoc() {
        Document Doc = ParseLrc("[00:01.00]<00:01.00>one <00:01.50>two\n\n[00:05.00]three\n", 10'000);
        Doc.Origin = Source::Lrclib;
        Doc.Attribution = "LRCLIB";
        return Doc;
    }

    /** A provider that answers what it's told and counts calls. */
    struct FakeProvider final : ILyricsProvider {
        const char* Name = "fake";
        Result<std::optional<ProviderAnswer>> Answer = std::optional<ProviderAnswer>{};
        std::atomic<int> Calls{0};
        std::chrono::milliseconds Delay{0};
        const char* GetName() const override { return Name; }
        Result<std::optional<ProviderAnswer>> Fetch(const TrackQuery&, const std::stop_token&) override {
            ++Calls;
            std::this_thread::sleep_for(Delay);
            return Answer;
        }
    };

    ProviderAnswer AnswerWith(const int Score, const char* Text) {
        Document Doc = ParseLrc(std::string("[00:01.00]") + Text, 0);
        return ProviderAnswer{.Doc = std::move(Doc), .Confidence = Score};
    }

    const std::string Id = "abcdefghijk";
} // namespace

// --- LyricsCache (8.1.4) ---

TEST(LyricsCache, FileNamesAreHashesAndBadIdsAreRefused) {
    const std::string Name = LyricsCache::FileNameFor(Id);
    EXPECT_EQ(Name.size(), 64u + 5u);
    EXPECT_TRUE(Name.ends_with(".json"));
    EXPECT_EQ(Name.find(Id), std::string::npos) << "the raw id never reaches the file system";
    for (const char* Bad : {"", "../../../x", "abcdefghij", "abcdefghijkl", "abc/efghijk", "abc\\efghijk", "abcdefghij."}) {
        EXPECT_TRUE(LyricsCache::FileNameFor(Bad).empty()) << Bad;
    }
    LyricsCache Cache(FreshDir("badids"));
    EXPECT_FALSE(Cache.Load("../../../etc"));
    EXPECT_FALSE(Cache.Store("..\\..\\x", std::nullopt));
}

TEST(LyricsCache, RoundTripKeepsDocumentAndAttribution) {
    LyricsCache Cache(FreshDir("roundtrip"));
    const Document Original = SyncedDoc();
    ASSERT_TRUE(Cache.Store(Id, Original));
    Result<std::optional<LyricsCache::Entry>> Hit = Cache.Load(Id);
    ASSERT_TRUE(Hit && *Hit && (*Hit)->Doc);
    const Document& Doc = *(*Hit)->Doc;
    EXPECT_EQ(Doc.VideoId, Id);
    EXPECT_TRUE(Doc.bSynced);
    EXPECT_TRUE(Doc.bWordTimed);
    EXPECT_EQ(Doc.Origin, Source::Lrclib);
    EXPECT_EQ(Doc.Attribution, "LRCLIB");
    ASSERT_EQ(Doc.Lines.size(), Original.Lines.size());
    for (std::size_t I = 0; I < Doc.Lines.size(); ++I) {
        EXPECT_EQ(Doc.Lines[I].StartMs, Original.Lines[I].StartMs);
        EXPECT_EQ(Doc.Lines[I].EndMs, Original.Lines[I].EndMs);
        EXPECT_EQ(Doc.Lines[I].Text, Original.Lines[I].Text);
        EXPECT_EQ(Doc.Lines[I].Verse, Original.Lines[I].Verse);
        EXPECT_EQ(Doc.Lines[I].Words.size(), Original.Lines[I].Words.size());
    }
}

TEST(LyricsCache, TtlsForSyncedPlainAndNegative) {
    std::int64_t Now = 1'000'000;
    LyricsCache Cache(FreshDir("ttl"), [&] { return Now; });
    const std::string PlainId = "plainplain1";
    const std::string NegId = "negativeneg";
    ASSERT_TRUE(Cache.Store(Id, SyncedDoc()));
    Document Plain = ParsePlain("just text");
    ASSERT_TRUE(Cache.Store(PlainId, Plain));
    ASSERT_TRUE(Cache.Store(NegId, std::nullopt));

    Result<std::optional<LyricsCache::Entry>> Negative = Cache.Load(NegId);
    ASSERT_TRUE(Negative && *Negative);
    EXPECT_FALSE((*Negative)->Doc) << "a remembered negative";

    Now += LyricsCache::NegativeTtlSeconds + 1;
    EXPECT_FALSE(*Cache.Load(NegId));
    EXPECT_TRUE(*Cache.Load(PlainId));
    Now += LyricsCache::PlainTtlSeconds;
    EXPECT_FALSE(*Cache.Load(PlainId));
    EXPECT_TRUE(*Cache.Load(Id));
    Now += LyricsCache::SyncedTtlSeconds;
    EXPECT_FALSE(*Cache.Load(Id));
}

TEST(LyricsCache, TamperedOrForeignFilesAreMissesAndDeleted) {
    const auto Dir = FreshDir("tamper");
    LyricsCache Cache(Dir);
    ASSERT_TRUE(Cache.Store(Id, SyncedDoc()));
    const auto Path = Dir / LyricsCache::FileNameFor(Id);
    for (const char* Body : {"garbage", "{}", R"({"v":1,"id":"otherid0000","at":1,"negative":true})",
                             R"({"v":1,"id":"abcdefghijk","at":1,"negative":false,"doc":{"synced":true,"origin":"evil","attribution":"","lines":[]}})",
                             R"({"v":1,"id":"abcdefghijk","at":1,"negative":false,"doc":{"synced":true,"origin":"lrclib","attribution":"","lines":[{"s":5,"e":1,"t":"x","v":0,"w":[]}]}})",
                             R"({"v":2,"id":"abcdefghijk","at":1,"negative":true})"}) {
        std::ofstream(Path, std::ios::binary) << Body;
        Result<std::optional<LyricsCache::Entry>> Hit = Cache.Load(Id);
        ASSERT_TRUE(Hit) << Body;
        EXPECT_FALSE(*Hit) << Body;
        EXPECT_FALSE(std::filesystem::exists(Path)) << Body;
    }
}

TEST(LyricsCache, PruneDropsTempFilesAndTheOldestBeyondTheCap) {
    const auto Dir = FreshDir("prune");
    LyricsCache Cache(Dir);
    const std::vector<std::string> Ids = {"aaaaaaaaaaa", "bbbbbbbbbbb", "ccccccccccc"};
    for (const std::string& V : Ids) {
        ASSERT_TRUE(Cache.Store(V, std::nullopt));
        std::filesystem::last_write_time(Dir / LyricsCache::FileNameFor(V), std::filesystem::file_time_type::clock::now() -
                                                                              std::chrono::hours(static_cast<int>(10 - (&V - Ids.data()))));
    }
    std::ofstream(Dir / "leftover.json.tmp") << "x";
    EXPECT_EQ(Cache.Prune(2), 2u);
    EXPECT_FALSE(*Cache.Load("aaaaaaaaaaa")) << "the oldest went";
    EXPECT_TRUE(*Cache.Load("ccccccccccc"));
}

// --- LyricsOffsetStore (8.2.3) ---

TEST(LyricsOffsetStore, RoundsClampsPersistsAndHashes) {
    const auto Dir = FreshDir("offsets");
    const auto File = Dir / "lyrics_offsets.json";
    {
        LyricsOffsetStore Store(File);
        EXPECT_EQ(Store.Get(Id), 0);
        EXPECT_EQ(*Store.Set(Id, 120), 100);
        EXPECT_EQ(*Store.Set("zzzzzzzzzzz", -126), -150);
        EXPECT_EQ(*Store.Set("yyyyyyyyyyy", 999'999), LyricsOffsetStore::MaxOffsetMs);
        EXPECT_FALSE(Store.Set("../x", 50));
    }
    LyricsOffsetStore Reloaded(File);
    EXPECT_EQ(Reloaded.Get(Id), 100);
    EXPECT_EQ(Reloaded.Get("zzzzzzzzzzz"), -150);
    EXPECT_EQ(*Reloaded.Set(Id, 20), 0) << "rounds to zero, which removes it";
    EXPECT_EQ(Reloaded.Get(Id), 0);
    std::ifstream In(File);
    const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    EXPECT_EQ(Text.find("zzzzzzzzzzz"), std::string::npos) << "ids are stored hashed";
    EXPECT_EQ(LyricsOffsetStore::Normalise(-25), -50);
    EXPECT_EQ(LyricsOffsetStore::Normalise(24), 0);
    EXPECT_EQ(LyricsOffsetStore::Normalise(std::numeric_limits<std::int64_t>::min()), -LyricsOffsetStore::MaxOffsetMs);
}

TEST(LyricsOffsetStore, CorruptFileStartsEmpty) {
    const auto Dir = FreshDir("offsets-corrupt");
    std::filesystem::create_directories(Dir);
    std::ofstream(Dir / "o.json") << R"({"offsets":{"short":5,"0000000000000000000000000000000000000000000000000000000000000000":"x"}})";
    LyricsOffsetStore Store(Dir / "o.json");
    EXPECT_EQ(Store.Get(Id), 0);
    EXPECT_TRUE(Store.Set(Id, 50));
}

// --- Chain and service (8.1) ---

TEST(LyricsChain, StopsAtTheFirstConfidentAnswer) {
    FakeProvider A, B, C;
    A.Answer = std::optional<ProviderAnswer>{};
    B.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::LrclibExactSynced, "b")};
    C.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmPlain, "c")};
    Result<std::optional<ProviderAnswer>> R = LyricsService::RunChain({&A, &B, &C}, TrackQuery{}, {});
    ASSERT_TRUE(R && *R);
    EXPECT_EQ((*R)->Doc.Lines[0].Text, "b");
    EXPECT_EQ(C.Calls, 0);
}

TEST(LyricsChain, KeepsTheBestBelowTheCutAndDropsTheUnsure) {
    FakeProvider A, B, C;
    A.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::Minimum - 1, "unsure")};
    B.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::LrclibSearchLooseSynced, "loose")};
    C.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmPlain, "plain")};
    Result<std::optional<ProviderAnswer>> R = LyricsService::RunChain({&A, &B, &C}, TrackQuery{}, {});
    ASSERT_TRUE(R && *R);
    EXPECT_EQ((*R)->Doc.Lines[0].Text, "loose");
    EXPECT_EQ(C.Calls, 1);
}

TEST(LyricsChain, ErrorsOnlyWinWhenNobodyAnswered) {
    FakeProvider A, B;
    A.Answer = MakeError(ErrorCode::NetworkUnavailable, "offline");
    B.Answer = std::optional<ProviderAnswer>{};
    Result<std::optional<ProviderAnswer>> R = LyricsService::RunChain({&A, &B}, TrackQuery{}, {});
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::NetworkUnavailable);
    B.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmPlain, "x")};
    EXPECT_TRUE(*LyricsService::RunChain({&A, &B}, TrackQuery{}, {}));
}

TEST(LyricsService, CacheThenChainThenNegativeAndOffset) {
    const auto Dir = FreshDir("service");
    LyricsCache Cache(Dir / "lyrics");
    LyricsOffsetStore Offsets(Dir / "offsets.json");
    FakeProvider P;
    P.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmTimed, "hit")};
    LyricsService Service(Cache, Offsets, {&P});
    int Describes = 0;
    const auto Describe = [&](const std::stop_token&) -> Result<TrackQuery> {
        ++Describes;
        return TrackQuery{.Title = "t", .Artist = "a"};
    };
    ASSERT_TRUE(Service.SetOffset(Id, 250));
    Result<std::optional<Document>> First = Service.Get(Id, Describe, {});
    ASSERT_TRUE(First && *First);
    EXPECT_EQ((*First)->VideoId, Id);
    EXPECT_EQ((*First)->OffsetMs, 250);
    Result<std::optional<Document>> Second = Service.Get(Id, Describe, {});
    ASSERT_TRUE(Second && *Second);
    EXPECT_EQ(P.Calls, 1) << "the second read is a cache hit";
    EXPECT_EQ(Describes, 1);

    const std::string Other = "otherother0";
    P.Answer = std::optional<ProviderAnswer>{};
    EXPECT_FALSE(*Service.Get(Other, Describe, {}));
    EXPECT_FALSE(*Service.Get(Other, Describe, {}));
    EXPECT_EQ(P.Calls, 2) << "a negative result is remembered";

    const std::string Flaky = "flakyflaky0";
    P.Answer = MakeError(ErrorCode::Timeout, "slow");
    EXPECT_FALSE(Service.Get(Flaky, Describe, {}));
    P.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmTimed, "later")};
    EXPECT_TRUE(*Service.Get(Flaky, Describe, {})) << "a failure is not cached";

    EXPECT_FALSE(Service.Get("bad", Describe, {}));
}

TEST(LyricsService, ConcurrentRequestsForOneTrackRunTheChainOnce) {
    const auto Dir = FreshDir("service-concurrent");
    LyricsCache Cache(Dir / "lyrics");
    LyricsOffsetStore Offsets(Dir / "offsets.json");
    FakeProvider P;
    P.Delay = std::chrono::milliseconds(100);
    P.Answer = std::optional<ProviderAnswer>{AnswerWith(Confidence::YtmTimed, "once")};
    LyricsService Service(Cache, Offsets, {&P});
    const auto Describe = [](const std::stop_token&) -> Result<TrackQuery> { return TrackQuery{}; };
    std::vector<std::jthread> Threads;
    std::atomic<int> Hits{0};
    for (int I = 0; I < 4; ++I) {
        Threads.emplace_back([&] {
            if (Result<std::optional<Document>> R = Service.Get(Id, Describe, {}); R && *R) {
                ++Hits;
            }
        });
    }
    Threads.clear();
    EXPECT_EQ(Hits, 4);
    EXPECT_EQ(P.Calls, 1);
}
