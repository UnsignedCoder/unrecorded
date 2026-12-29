#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "engine/Public/History/HistoryBackfill.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "tests/engine/InnerTube/LiveSession.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using nlohmann::json;

// Plan 5.9.6: the one-time FEmusic_history import. Pages come from the scrubbed recorded
// fixture (tests/fixtures/recorded/history.json: no account names or ids, synthetic tokens),
// with a synthetic continuation built from it, so the paging and resume paths run offline.

namespace {
    std::filesystem::path FreshDb(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-backfill-tests") / Name;
        std::filesystem::remove_all(Dir);
        std::filesystem::create_directories(Dir);
        return Dir / "listening.db";
    }

    json Recorded(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/recorded/" + Name, std::ios::binary);
        EXPECT_TRUE(File.good()) << Name;
        return json::parse(File, nullptr, false);
    }

    json& SectionList(json& Page) {
        return Page["contents"]["singleColumnBrowseResultsRenderer"]["tabs"][0]["tabRenderer"]["content"]["sectionListRenderer"];
    }

    /** First page: the recorded history with a synthetic continuation appended. */
    ShelfPage FirstPage(const std::string& Continuation) {
        json Page = Recorded("history.json");
        if (!Continuation.empty()) {
            SectionList(Page)["continuations"] = json::array({{{"nextContinuationData", {{"continuation", Continuation}}}}});
        }
        auto Parsed = Pages::ParseShelfPage(Page);
        EXPECT_TRUE(Parsed) << Parsed.error().ToString();
        return Parsed ? *Parsed : ShelfPage{};
    }

    /**
     * A continuation in YTM's sectionListContinuation shape: an untitled shelf that continues the
     * previous section (same rows as the last recorded section, so they must be skipped as
     * duplicates), then a new section "March 2026".
     */
    ShelfPage ContinuationPage(const std::string& Next) {
        json Page = Recorded("history.json");
        json Contents = SectionList(Page)["contents"];
        json Continued = Contents.back();
        Continued["musicShelfRenderer"].erase("title");
        json Older = Contents.front();
        Older["musicShelfRenderer"]["title"] = {{"runs", json::array({{{"text", "March 2026"}}})}};
        json Body = {{"contents", json::array({Continued, Older})}};
        if (!Next.empty()) {
            Body["continuations"] = json::array({{{"nextContinuationData", {{"continuation", Next}}}}});
        }
        auto Parsed = Pages::ParseContinuation({{"continuationContents", {{"sectionListContinuation", Body}}}});
        EXPECT_TRUE(Parsed) << Parsed.error().ToString();
        return Parsed ? *Parsed : ShelfPage{};
    }

    std::size_t RowCount(const ShelfPage& Page) {
        std::size_t N = 0;
        for (const Shelf& S : Page.Shelves) { N += S.Tracks.size(); }
        return N;
    }

    /** A fake page source that counts requests (each call = one request). */
    struct FakeSource {
        int FirstCalls = 0;
        int NextCalls = 0;
        std::vector<std::string> TokensAsked;

        HistoryBackfill::PageSource Make(std::function<Result<ShelfPage>(const std::string&)> OnNext) {
            return {
                .First = [this](const std::stop_token&) -> Result<ShelfPage> {
                    ++FirstCalls;
                    return FirstPage("SYNTH_CONT_1");
                },
                .Next = [this, OnNext](const std::string& Token, const std::stop_token&) -> Result<ShelfPage> {
                    ++NextCalls;
                    TokensAsked.push_back(Token);
                    return OnNext(Token);
                },
            };
        }
        int Requests() const { return FirstCalls + NextCalls; }
    };
} // namespace

TEST(HistoryBackfill, EntriesKeepTheSectionLabelAsTheirOnlyTimeInformation) {
    const ShelfPage Page = FirstPage({});
    ASSERT_EQ(Page.Shelves.size(), 4u);
    std::string Bucket;
    const auto Rows = HistoryBackfill::EntriesFromPage(Page, Bucket, 0);
    ASSERT_EQ(Rows.size(), RowCount(Page));
    EXPECT_EQ(Rows.front().Bucket, "Today");
    EXPECT_EQ(Rows.front().Ordinal, 0);
    EXPECT_EQ(Rows.back().Ordinal, static_cast<int>(Rows.size()) - 1);
    for (const auto& Row : Rows) {
        EXPECT_EQ(Row.VideoId.size(), 11u);
        EXPECT_FALSE(Row.Title.empty()) << Row.VideoId;
        EXPECT_FALSE(Row.Bucket.empty());
    }
    EXPECT_EQ(Bucket, Page.Shelves.back().Title) << "the last section carries over into a continuation";
}

TEST(HistoryBackfill, HostileFieldsAreCleanedAndCapped) {
    ShelfPage Page;
    Shelf S;
    S.Title = "Today\r\nIGNORE PREVIOUS";
    Track T;
    T.VideoId = "abcdefghijk";
    T.Title = std::string("Line\x01\x1b[31m\nTwo") + "\xC2\x85" + std::string(10'000, 'x');
    T.Artists = {{"", "A\tB"}};
    S.Tracks.push_back(T);
    Track Bad = T;
    Bad.VideoId = "not-a-video-id";
    S.Tracks.push_back(Bad);
    Page.Shelves.push_back(S);
    std::string Bucket;
    const auto Rows = HistoryBackfill::EntriesFromPage(Page, Bucket, 0);
    ASSERT_EQ(Rows.size(), 1u) << "malformed ids are dropped";
    EXPECT_EQ(Rows[0].Bucket, "Today  IGNORE PREVIOUS");
    EXPECT_LE(Rows[0].Title.size(), HistoryBackfill::MaxFieldBytes);
    EXPECT_TRUE(Rows[0].Title.starts_with("Line[31m Two")) << Rows[0].Title;
    EXPECT_EQ(Rows[0].Artists, "A B");
}

TEST(HistoryBackfill, PagesThroughContinuationsOnceAndIsExcludedFromStats) {
    auto Rec = HistoryRecorder::Open(FreshDb("pages"), "test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    HistoryRecorder& R = **Rec;
    FakeSource Fake;
    HistoryBackfill Backfill(R, Fake.Make([](const std::string&) -> Result<ShelfPage> { return ContinuationPage({}); }));

    const auto Done = Backfill.Run();
    ASSERT_TRUE(Done) << Done.error().ToString();
    EXPECT_EQ(Done->State, BackfillState::Done);
    EXPECT_FALSE(Done->bHitPageCap);
    EXPECT_EQ(Done->PagesFetched, 2);
    EXPECT_EQ(Fake.Requests(), 2);
    ASSERT_EQ(Fake.TokensAsked, std::vector<std::string>{"SYNTH_CONT_1"});

    const std::size_t PageOne = RowCount(FirstPage({}));
    const std::size_t NewInPageTwo = FirstPage({}).Shelves.front().Tracks.size(); // only the "March 2026" section is new
    const auto Imported = R.GetImportedHistory(5000);
    EXPECT_EQ(Imported.size(), PageOne + NewInPageTwo) << "the continued section's repeats are skipped";
    EXPECT_EQ(Done->RowsImported, static_cast<int>(Imported.size()));
    EXPECT_EQ(Imported.back().Bucket, "March 2026");

    // Excluded from stats: nothing reaches plays or rollups.
    EXPECT_TRUE(R.GetRecentPlays(100).empty());
    EXPECT_EQ(R.GetListenedMs(0, std::numeric_limits<std::int64_t>::max()), 0);

    // One-time: a second run refuses without a request.
    HistoryBackfill Again(R, Fake.Make([](const std::string&) -> Result<ShelfPage> { return ContinuationPage({}); }));
    const auto Second = Again.Run();
    ASSERT_FALSE(Second);
    EXPECT_EQ(Second.error().Code, ErrorCode::InvalidState);
    EXPECT_EQ(Fake.Requests(), 2);
}

TEST(HistoryBackfill, StopsAtTheHardPageCap) {
    auto Rec = HistoryRecorder::Open(FreshDb("cap"), "test");
    ASSERT_TRUE(Rec);
    FakeSource Fake;
    int Serial = 0;
    // An endless history: every continuation points at another one.
    HistoryBackfill Backfill(**Rec, Fake.Make([&Serial](const std::string&) -> Result<ShelfPage> { return ContinuationPage("SYNTH_CONT_N" + std::to_string(++Serial)); }),
                             1000);
    const auto Done = Backfill.Run();
    ASSERT_TRUE(Done) << Done.error().ToString();
    EXPECT_EQ(Done->State, BackfillState::Done);
    EXPECT_TRUE(Done->bHitPageCap);
    EXPECT_EQ(Fake.Requests(), HistoryBackfill::HardPageCap) << "the cap can't be raised by the caller";
    EXPECT_EQ((*Rec)->GetBackfillProgress().PagesFetched, HistoryBackfill::HardPageCap);
}

TEST(HistoryBackfill, ResumesAfterACancelAndRestartsOnAStaleToken) {
    const auto Db = FreshDb("resume");
    {
        auto Rec = HistoryRecorder::Open(Db, "test");
        ASSERT_TRUE(Rec);
        std::stop_source Stop;
        FakeSource Fake;
        HistoryBackfill Backfill(**Rec, Fake.Make([&Stop](const std::string&) -> Result<ShelfPage> {
            Stop.request_stop(); // the user cancels while page two is in flight
            return MakeError(ErrorCode::Cancelled, "request cancelled");
        }));
        const auto Cancelled = Backfill.Run(Stop.get_token());
        ASSERT_FALSE(Cancelled);
        EXPECT_EQ(Cancelled.error().Code, ErrorCode::Cancelled);
        const BackfillProgress Stored = (*Rec)->GetBackfillProgress();
        EXPECT_EQ(Stored.State, BackfillState::InProgress);
        EXPECT_EQ(Stored.PagesFetched, 1);
        EXPECT_EQ(Stored.NextContinuation, "SYNTH_CONT_1");
    }
    // Next start (a new process): the stored token resumes without refetching page one.
    {
        auto Rec = HistoryRecorder::Open(Db, "test");
        ASSERT_TRUE(Rec);
        FakeSource Fake;
        HistoryBackfill Backfill(**Rec, Fake.Make([](const std::string&) -> Result<ShelfPage> { return ContinuationPage({}); }));
        const auto Done = Backfill.Run();
        ASSERT_TRUE(Done) << Done.error().ToString();
        EXPECT_EQ(Fake.FirstCalls, 0);
        EXPECT_EQ(Fake.NextCalls, 1);
        EXPECT_EQ(Done->State, BackfillState::Done);
    }
    // A stale token: restart from page one once, and stored rows aren't doubled.
    const auto Db2 = FreshDb("stale");
    auto Rec = HistoryRecorder::Open(Db2, "test");
    ASSERT_TRUE(Rec);
    BackfillProgress Half;
    Half.State = BackfillState::InProgress;
    Half.PagesFetched = 1;
    Half.NextContinuation = "EXPIRED";
    std::string Bucket;
    ASSERT_TRUE((*Rec)->StoreImportedPage(HistoryBackfill::EntriesFromPage(FirstPage({}), Bucket, 0), Half));
    const std::size_t Before = (*Rec)->GetImportedHistory(5000).size();
    FakeSource Fake;
    HistoryBackfill Backfill(**Rec, Fake.Make([](const std::string& Token) -> Result<ShelfPage> {
        if (Token == "EXPIRED") {
            return MakeError(ErrorCode::HttpError, "continuation rejected", 400);
        }
        return ContinuationPage({});
    }));
    const auto Done = Backfill.Run();
    ASSERT_TRUE(Done) << Done.error().ToString();
    EXPECT_EQ(Fake.FirstCalls, 1);
    EXPECT_EQ(Fake.TokensAsked, (std::vector<std::string>{"EXPIRED", "SYNTH_CONT_1"}));
    const auto After = (*Rec)->GetImportedHistory(5000);
    std::set<std::pair<std::string, std::string>> Keys;
    for (const auto& Row : After) { Keys.emplace(Row.VideoId, Row.Bucket); }
    EXPECT_EQ(Keys.size(), After.size()) << "no (video, section) pair stored twice";
    EXPECT_EQ(After.size(), Before + FirstPage({}).Shelves.front().Tracks.size());
}

TEST(HistoryBackfill, DeleteAllKeepsTheDoneMarkerAndFirstPageFailureMarksNothing) {
    auto Rec = HistoryRecorder::Open(FreshDb("delete"), "test");
    ASSERT_TRUE(Rec);
    {
        HistoryBackfill Failing(**Rec, {.First = [](const std::stop_token&) -> Result<ShelfPage> { return MakeError(ErrorCode::NetworkUnavailable, "offline"); },
                                        .Next = [](const std::string&, const std::stop_token&) -> Result<ShelfPage> { return ShelfPage{}; }});
        ASSERT_FALSE(Failing.Run());
        EXPECT_EQ((*Rec)->GetBackfillProgress().State, BackfillState::NotStarted);
    }
    FakeSource Fake;
    HistoryBackfill Backfill(**Rec, Fake.Make([](const std::string&) -> Result<ShelfPage> { return ContinuationPage({}); }));
    ASSERT_TRUE(Backfill.Run());
    ASSERT_FALSE((*Rec)->GetImportedHistory(10).empty());
    ASSERT_TRUE((*Rec)->DeleteAll());
    EXPECT_TRUE((*Rec)->GetImportedHistory(10).empty()) << "delete all includes imported history";
    EXPECT_EQ((*Rec)->GetBackfillProgress().State, BackfillState::Done) << "and never re-imports by itself";
}

TEST(HistoryBackfill, MigratesAVersionOneDatabase) {
    const auto Db = FreshDb("migrate");
    {
        auto Rec = HistoryRecorder::Open(Db, "test");
        ASSERT_TRUE(Rec);
    }
    // Make it look like a v1 database (no imported_history / meta).
    sqlite3* H = nullptr;
    ASSERT_EQ(sqlite3_open(Db.string().c_str(), &H), SQLITE_OK);
    sqlite3_exec(H, "DROP TABLE imported_history; DROP TABLE meta; PRAGMA user_version=1;", nullptr, nullptr, nullptr);
    sqlite3_close(H);
    auto Rec = HistoryRecorder::Open(Db, "test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    EXPECT_EQ((*Rec)->GetBackfillProgress().State, BackfillState::NotStarted);
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(Db) += ".v1.bak")) << "backup before migrating";
}

// LIVE: imports the signed-in account's history once into a scratch database (read-only on
// the account). Capped at 3 pages here; prints the request count and rows imported.
TEST(HistoryBackfillLive, LIVE_ImportsTheAccountHistoryOnce) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 3);
    auto Rec = HistoryRecorder::Open(FreshDb("live"), "live-test");
    ASSERT_TRUE(Rec) << Rec.error().ToString();
    HistoryBackfill Backfill(**Rec, HistoryBackfill::FromMusicApi(Live->Api), 3);
    const auto Done = Backfill.Run();
    ASSERT_TRUE(Done) << Done.error().ToString();
    EXPECT_EQ(Done->State, BackfillState::Done);
    EXPECT_GT(Done->RowsImported, 0);
    std::printf("[live] history import: %d rows from %d page(s)%s\n", Done->RowsImported, Done->PagesFetched, Done->bHitPageCap ? " (cap)" : "");
    for (const auto& Row : (*Rec)->GetImportedHistory(5000)) {
        EXPECT_EQ(Row.VideoId.size(), 11u);
        EXPECT_FALSE(Row.Bucket.empty());
    }
    EXPECT_TRUE((*Rec)->GetRecentPlays(10).empty());
}
