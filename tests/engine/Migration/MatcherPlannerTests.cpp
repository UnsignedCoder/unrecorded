// Pure parts of the migration: the track matcher (ADR-0193), the job state machine and its file
// (ADR-0194), the match cache, and the two-way sync planner and guard (ADR-0195).
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "engine/Public/Migration/MatchCache.h"
#include "engine/Public/Migration/MigrationJob.h"
#include "engine/Public/Migration/SyncPlanner.h"
#include "engine/Public/Migration/TrackMatcher.h"
#include "tests/engine/Migration/MigrationFakes.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::MigrationTest;

namespace {
    SourceTrack Src(const std::string& Title, const std::vector<std::string>& Artists, const int DurationMs = 0, const std::string& Album = {}) {
        SourceTrack T;
        T.Title = Title;
        T.Artists = Artists;
        T.DurationMs = DurationMs;
        T.Album = Album;
        return T;
    }

    std::filesystem::path TempFile(const std::string& Name) {
        const std::filesystem::path Dir = Testing::TestTempDir("ytm-tests-migration");
        std::filesystem::create_directories(Dir);
        std::error_code Ec;
        std::filesystem::remove(Dir / Name, Ec);
        return Dir / Name;
    }
} // namespace

// --- Normalisation ---

TEST(TrackMatcher, NormalisesCreditsRemastersPunctuationAndDiacritics) {
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Don't Stop Me Now - 2011 Remaster"), "dont stop me now");
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Don\xE2\x80\x99t Stop Me Now (Remastered 2009)"), "dont stop me now");
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Señorita (feat. Someone)"), "senorita");
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Song feat. Other Person"), "song");
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Ça Plane Pour Moi [Deluxe Edition]"), "ca plane pour moi");
    EXPECT_EQ(TrackMatcher::NormaliseTitle("Rock & Roll"), "rock and roll");
    EXPECT_EQ(TrackMatcher::NormaliseArtist("The Beatles"), "beatles");
    EXPECT_EQ(TrackMatcher::NormaliseArtist("Beyoncé"), "beyonce");
    EXPECT_EQ(TrackMatcher::NormaliseArtist("JAY-Z"), "jay z");
}

TEST(TrackMatcher, VersionTagsAndArtistSplitting) {
    EXPECT_EQ(TrackMatcher::VersionTags("Song (Live at Wembley)"), std::vector<std::string>{"live"});
    EXPECT_EQ(TrackMatcher::VersionTags("Song - Acoustic Version"), std::vector<std::string>{"acoustic"});
    EXPECT_TRUE(TrackMatcher::VersionTags("Live Forever").empty()) << "a tag word in the main title is just a word";
    EXPECT_TRUE(TrackMatcher::VersionTags("Song - 2011 Remaster").empty());
    EXPECT_EQ(TrackMatcher::SplitArtists("A, B & C feat. D"), (std::vector<std::string>{"A", "B", "C", "D"}));
}

TEST(TrackMatcher, SearchQueryDropsPackagingButKeepsVersions) {
    EXPECT_EQ(TrackMatcher::SearchQuery(Src("Bohemian Rhapsody - Remastered 2011", {"Queen"})), "Bohemian Rhapsody Queen");
    const std::string Q = TrackMatcher::SearchQuery(Src("Song (feat. X) (Live)", {"A feat. B"}));
    EXPECT_NE(Q.find("(Live)"), std::string::npos);
    EXPECT_EQ(Q.find("feat"), std::string::npos);
    EXPECT_TRUE(Q.ends_with(" A"));
}

// --- Scoring fixtures: the tricky titles ---

TEST(TrackMatcher, ExactAndRemasterMatchesAreConfident) {
    const SourceTrack S = Src("Don't Stop Me Now - 2011 Remaster", {"Queen"}, 209'000, "Jazz (2011 Remaster)");
    const MatchOutcome M = TrackMatcher::Classify(S, {Song(Vid("ok"), "Don't Stop Me Now", "Queen", 210, "Jazz"),
                                                      Song(Vid("live"), "Don't Stop Me Now (Live At Wembley)", "Queen", 260)});
    EXPECT_EQ(M.Confidence, MatchConfidence::Matched);
    EXPECT_EQ(M.VideoId, Vid("ok"));
    ASSERT_EQ(M.Candidates.size(), 2u);
    EXPECT_GT(M.Candidates[0].Score, M.Candidates[1].Score + 0.2);
}

TEST(TrackMatcher, ALiveVersionNeverMatchesTheStudioSongWithConfidence) {
    const SourceTrack S = Src("Yellow", {"Coldplay"}, 266'000);
    const MatchOutcome M = TrackMatcher::Classify(S, {Song(Vid("live"), "Yellow (Live)", "Coldplay", 280)});
    EXPECT_NE(M.Confidence, MatchConfidence::Matched);
}

TEST(TrackMatcher, FeaturedArtistInTheTitleStillMatches) {
    const SourceTrack S = Src("Old Town Road (feat. Billy Ray Cyrus) - Remix", {"Lil Nas X", "Billy Ray Cyrus"}, 157'000);
    const MatchOutcome M = TrackMatcher::Classify(S, {Song(Vid("remix"), "Old Town Road (Remix) (feat. Billy Ray Cyrus)", "Lil Nas X", 157),
                                                      Song(Vid("orig"), "Old Town Road", "Lil Nas X", 113)});
    EXPECT_EQ(M.Confidence, MatchConfidence::Matched);
    EXPECT_EQ(M.VideoId, Vid("remix"));
}

TEST(TrackMatcher, WrongArtistOrWrongDurationIsNotConfident) {
    const SourceTrack S = Src("Hello", {"Adele"}, 295'000);
    EXPECT_NE(TrackMatcher::Classify(S, {Song(Vid("lr"), "Hello", "Lionel Richie", 247)}).Confidence, MatchConfidence::Matched);
    const MatchOutcome None = TrackMatcher::Classify(S, {Song(Vid("x"), "Something Else Entirely", "Nobody", 30)});
    EXPECT_EQ(None.Confidence, MatchConfidence::NotFound);
    EXPECT_EQ(TrackMatcher::Classify(S, {}).Confidence, MatchConfidence::NotFound);
}

TEST(TrackMatcher, TwoEquallyGoodDifferentSongsAreUncertain) {
    // The export has no durations: two "Intro" songs by the same artist can't be told apart.
    const SourceTrack S = Src("Intro", {"The xx"});
    const MatchOutcome M = TrackMatcher::Classify(S, {Song(Vid("a"), "Intro", "The xx", 127, "xx"), Song(Vid("b"), "Intro", "The xx", 200, "Other")});
    // Same title and artist: treated as the same song uploaded twice, so it still matches.
    EXPECT_EQ(M.Confidence, MatchConfidence::Matched);
    const SourceTrack Vague = Src("Intro", {});
    EXPECT_NE(TrackMatcher::Classify(Vague, {Song(Vid("a"), "Intro Part 2", "X", 127), Song(Vid("b"), "Intro Part 3", "Y", 200)}).Confidence,
              MatchConfidence::Matched);
}

TEST(TrackMatcher, InvalidAndDuplicateCandidatesAreIgnored) {
    Track Bad = Song("short", "Hello", "Adele");
    Track Unavailable = Song(Vid("gone"), "Hello", "Adele", 295);
    Unavailable.bIsAvailable = false;
    const MatchOutcome M = TrackMatcher::Classify(Src("Hello", {"Adele"}, 295'000), {Bad, Unavailable, Song(Vid("ok"), "Hello", "Adele", 295), Song(Vid("ok"), "Hello", "Adele", 295)});
    ASSERT_EQ(M.Candidates.size(), 1u);
    EXPECT_EQ(M.VideoId, Vid("ok"));
}

// --- Match cache ---

TEST(MatchCache, UserChoicesSurviveAutomaticVerdictsAndReload) {
    const std::filesystem::path File = TempFile("matches.json");
    {
        MatchCache C(File);
        MatchOutcome Auto;
        Auto.Confidence = MatchConfidence::Uncertain;
        C.Put("sp:" + Sid("a"), Auto);
        C.PutUserChoice("sp:" + Sid("a"), Vid("pick"), false);
        Auto.Confidence = MatchConfidence::NotFound;
        C.Put("sp:" + Sid("a"), Auto); // a re-run never overwrites the user's pick
        C.PutSpotifyFor(Vid("v"), Sid("s"));
        C.PutSpotifyFor(Vid("none"), "");
        ASSERT_TRUE(C.Save());
    }
    MatchCache Again(File);
    Again.Load();
    ASSERT_TRUE(Again.Get("sp:" + Sid("a")));
    EXPECT_TRUE(Again.Get("sp:" + Sid("a"))->bUserChosen);
    EXPECT_EQ(Again.Get("sp:" + Sid("a"))->VideoId, Vid("pick"));
    EXPECT_EQ(Again.GetSpotifyFor(Vid("v")), Sid("s"));
    EXPECT_EQ(Again.GetSpotifyFor(Vid("none")), "");
    EXPECT_FALSE(Again.GetSpotifyFor(Vid("unknown")));
}

TEST(MatchCache, ABrokenFileIsTheSameAsNone) {
    const std::filesystem::path File = TempFile("matches-broken.json");
    {
        std::ofstream Out(File);
        Out << R"({"version":1,"forward":{"sp:x":{"confidence":"matched","video_id":"<script>"}}})" << "garbage";
    }
    MatchCache C(File);
    C.Load();
    EXPECT_TRUE(C.All().empty());
}

// --- Job state machine ---

namespace {
    SourceLibrary SmallLibrary() {
        SourceLibrary L;
        L.Origin = SourceOrigin::SpotifyExport;
        SourceTrack A = Src("Alpha", {"X"});
        A.Id = Sid("a");
        SourceTrack B = Src("Beta", {"Y"});
        B.Id = Sid("b");
        L.Liked = {A, B};
        SourcePlaylist P;
        P.Name = "Mix";
        P.Tracks = {B, A, B};
        L.Playlists = {P};
        L.Albums = {{Sid("al"), "Album", {"X"}}};
        return L;
    }
} // namespace

TEST(MigrationJob, MatchesEachSongOnceThenWritesThenReviews) {
    MigrationSelection Sel;
    Sel.bAlbums = true;
    MigrationJob J = MigrationJob::Create(SmallLibrary(), Sel, "account", 1);
    EXPECT_EQ(J.Tracks.size(), 2u) << "a song in Liked and a playlist is one entry";
    EXPECT_EQ(J.Playlists[0].TrackKeys.size(), 3u);
    MatchCache C(TempFile("job-cache.json"));

    MigrationStep S = J.Next(C);
    ASSERT_EQ(S.What, MigrationStep::Kind::MatchSong);
    MatchOutcome Matched;
    Matched.Confidence = MatchConfidence::Matched;
    Matched.VideoId = Vid("va");
    C.Put("sp:" + Sid("a"), Matched);
    MatchOutcome Unsure;
    Unsure.Confidence = MatchConfidence::Uncertain;
    C.Put("sp:" + Sid("b"), Unsure);
    EXPECT_EQ(J.Next(C).What, MigrationStep::Kind::None) << "every song has a verdict";

    J.Phase = MigrationPhase::Writing;
    S = J.Next(C);
    ASSERT_EQ(S.What, MigrationStep::Kind::LikeSong);
    EXPECT_EQ(S.Key, "sp:" + Sid("a"));
    J.LikedWritten.insert(S.Key);
    S = J.Next(C);
    ASSERT_EQ(S.What, MigrationStep::Kind::FillPlaylist) << "Beta is uncertain: never liked automatically";
    J.Playlists[0].WrittenKeys.insert("sp:" + Sid("a"));
    J.Playlists[0].YtmPlaylistId = "PL1";
    S = J.Next(C);
    ASSERT_EQ(S.What, MigrationStep::Kind::SaveAlbum);
    J.Albums[0].State = JobItemState::Done;
    EXPECT_EQ(J.Next(C).What, MigrationStep::Kind::EnterReview);

    C.PutUserChoice("sp:" + Sid("b"), Vid("vb"), false);
    S = J.Next(C);
    EXPECT_EQ(S.What, MigrationStep::Kind::LikeSong) << "a resolved review item is written";
    const MigrationCounts Counts = J.Count(C);
    EXPECT_EQ(Counts.Songs, 2);
    EXPECT_EQ(Counts.Matched, 2);
    EXPECT_EQ(Counts.AlbumsDone, 1);
}

TEST(MigrationJob, SurvivesARoundTripThroughItsFile) {
    MigrationJob J = MigrationJob::Create(SmallLibrary(), {}, "account", 42);
    J.Phase = MigrationPhase::Writing;
    J.LikedWritten.insert("sp:" + Sid("a"));
    J.Playlists[0].YtmPlaylistId = "PLx";
    J.Playlists[0].WrittenKeys.insert("sp:" + Sid("b"));
    J.FailedKeys.insert("sp:" + Sid("b"));
    const nlohmann::json Saved = nlohmann::json::parse(J.ToJson().dump());
    Result<MigrationJob> Back = MigrationJob::FromJson(Saved);
    ASSERT_TRUE(Back) << Back.error().ToString();
    EXPECT_EQ(Back->Phase, MigrationPhase::Writing);
    EXPECT_EQ(Back->AccountKey, "account");
    EXPECT_EQ(Back->Tracks.size(), 2u);
    EXPECT_EQ(Back->LikedWritten, J.LikedWritten);
    EXPECT_EQ(Back->Playlists[0].YtmPlaylistId, "PLx");
    EXPECT_EQ(Back->Playlists[0].WrittenKeys, J.Playlists[0].WrittenKeys);
    EXPECT_EQ(Back->FailedKeys, J.FailedKeys);

    EXPECT_FALSE(MigrationJob::FromJson(nlohmann::json::array()));
    EXPECT_FALSE(MigrationJob::FromJson(nlohmann::json{{"version", 99}}));
}

// --- Sync planner ---

namespace {
    SyncItem S(const std::string& N) { return {Sid(N), "Song " + N, "Artist", {}}; }
    SyncItem Y(const std::string& N) { return {Vid(N), "Song " + N, "Artist", "set-" + N}; }
    SyncLink L(const std::string& N) { return {Sid(N), Vid(N)}; }

    /** Maps by name: Spotify "x000..." <-> YouTube "x____"; names in Missing have no counterpart. */
    struct Mapper {
        std::set<std::string> Missing;
        int Calls = 0;
        SyncPlanner::MapFn ToYtm() {
            return [this](const SyncItem& I) -> std::optional<std::string> {
                ++Calls;
                const std::string N = I.Id.substr(0, I.Id.find('0'));
                if (Missing.contains(N)) {
                    return std::nullopt;
                }
                return Vid(N);
            };
        }
        SyncPlanner::MapFn ToSpotify() {
            return [this](const SyncItem& I) -> std::optional<std::string> {
                ++Calls;
                const std::string N = I.Id.substr(0, I.Id.find('_'));
                if (Missing.contains(N)) {
                    return std::nullopt;
                }
                return Sid(N);
            };
        }
    };

    int Count(const SyncPlan& P, const SyncOp Op) {
        return static_cast<int>(std::ranges::count_if(P.Changes, [&](const SyncChange& C) { return C.Op == Op; }));
    }
} // namespace

TEST(SyncPlanner, AddsAndRemovalsPropagateBothWays) {
    Mapper M;
    // Baseline a b c. Spotify removed b and added d; YouTube Music removed c and added e.
    const SyncPlan P = SyncPlanner::PlanTwoWay({L("a"), L("b"), L("c")}, {S("a"), S("c"), S("d")}, {Y("a"), Y("b"), Y("e")}, M.ToYtm(), M.ToSpotify());
    EXPECT_EQ(Count(P, SyncOp::AddToYtm), 1);
    EXPECT_EQ(Count(P, SyncOp::AddToSpotify), 1);
    EXPECT_EQ(Count(P, SyncOp::RemoveFromYtm), 1);
    EXPECT_EQ(Count(P, SyncOp::RemoveFromSpotify), 1);
    const auto Remove = std::ranges::find_if(P.Changes, [](const SyncChange& C) { return C.Op == SyncOp::RemoveFromYtm; });
    EXPECT_EQ(Remove->SetVideoId, "set-b") << "playlist removals carry the entry id";
    EXPECT_TRUE(P.Changes.front().Op == SyncOp::AddToYtm || P.Changes.front().Op == SyncOp::AddToSpotify) << "adds before removals";
    EXPECT_EQ(P.NewBaseline.size(), 3u); // a, d, e
}

TEST(SyncPlanner, NothingChangedMeansNoChangesAndNoLookups) {
    Mapper M;
    const SyncPlan P = SyncPlanner::PlanTwoWay({L("a"), L("b")}, {S("a"), S("b")}, {Y("a"), Y("b")}, M.ToYtm(), M.ToSpotify());
    EXPECT_TRUE(P.Changes.empty());
    EXPECT_EQ(M.Calls, 0) << "linked songs are never searched again";
}

TEST(SyncPlanner, ConflictRules) {
    Mapper M;
    // Both added x: linked, no change. Both removed b: link dropped, no change.
    SyncPlan P = SyncPlanner::PlanTwoWay({L("a"), L("b")}, {S("a"), S("x")}, {Y("a"), Y("x")}, M.ToYtm(), M.ToSpotify());
    EXPECT_TRUE(P.Changes.empty());
    EXPECT_EQ(P.NewBaseline.size(), 2u);
    EXPECT_FALSE(P.Notes.empty());

    // Add wins over remove: the linked Spotify copy was removed, but another Spotify copy of the
    // same song was added in the same interval: YouTube Music keeps it, re-linked.
    Mapper Re;
    const std::vector<SyncLink> Base = {{Sid("old"), Vid("a")}};
    P = SyncPlanner::PlanTwoWay(Base, {S("a")}, {Y("a")}, Re.ToYtm(), Re.ToSpotify());
    EXPECT_EQ(Count(P, SyncOp::RemoveFromYtm), 0);
    EXPECT_TRUE(P.Changes.empty());
    ASSERT_EQ(P.NewBaseline.size(), 1u);
    EXPECT_EQ(P.NewBaseline[0], L("a"));

    // An unmatched new song never causes anything.
    Mapper Miss;
    Miss.Missing = {"n"};
    P = SyncPlanner::PlanTwoWay({L("a")}, {S("a"), S("n")}, {Y("a")}, Miss.ToYtm(), Miss.ToSpotify());
    EXPECT_TRUE(P.Changes.empty());
    EXPECT_EQ(P.UnmatchedFromSpotify.size(), 1u);
}

TEST(SyncPlanner, SourceOfTruthMakesTheOtherSideMatch) {
    Mapper M;
    M.Missing = {"z"};
    // Spotify is the truth: a b. YouTube Music has b c z (z can't be mapped back).
    const SyncPlan P = SyncPlanner::PlanFromSource(SyncSide::Spotify, {S("a"), S("b")}, {Y("b"), Y("c"), Y("z")}, M.ToYtm(), M.ToSpotify());
    EXPECT_EQ(Count(P, SyncOp::AddToYtm), 1);
    EXPECT_EQ(Count(P, SyncOp::RemoveFromYtm), 2); // c (its Spotify counterpart isn't in the source) and z
    EXPECT_EQ(Count(P, SyncOp::AddToSpotify) + Count(P, SyncOp::RemoveFromSpotify), 0) << "the source is never touched";
    EXPECT_EQ(P.NewBaseline.size(), 2u);

    const SyncPlan Q = SyncPlanner::PlanFromSource(SyncSide::YouTubeMusic, {S("a"), S("b")}, {Y("b"), Y("c")}, M.ToYtm(), M.ToSpotify());
    EXPECT_EQ(Count(Q, SyncOp::AddToSpotify), 1);
    EXPECT_EQ(Count(Q, SyncOp::RemoveFromSpotify), 1);
    EXPECT_EQ(Count(Q, SyncOp::AddToYtm) + Count(Q, SyncOp::RemoveFromYtm), 0);
}

TEST(SyncPlanner, MassChangeGuard) {
    SyncPlan P;
    for (int I = 0; I < 30; ++I) {
        P.Changes.push_back({SyncOp::RemoveFromYtm, Sid(std::to_string(I)), Vid(std::to_string(I)), {}, {}, {}});
    }
    const SyncGuardLimits Limits;
    EXPECT_TRUE(SyncPlanner::CheckGuard(P, 1000, 1000, false, Limits).bTripped) << "more than 25 removals";
    P.Changes.resize(20);
    EXPECT_FALSE(SyncPlanner::CheckGuard(P, 1000, 1000, false, Limits).bTripped);
    EXPECT_TRUE(SyncPlanner::CheckGuard(P, 100, 100, false, Limits).bTripped) << "20% of the pair";
    EXPECT_FALSE(SyncPlanner::CheckGuard(P, 15, 15, false, Limits).bTripped) << "small pairs use the absolute limit only";
    P.Changes.resize(1);
    EXPECT_TRUE(SyncPlanner::CheckGuard(P, 1000, 1000, true, Limits).bTripped) << "one side reads as empty";
    P.Changes.clear();
    EXPECT_FALSE(SyncPlanner::CheckGuard(P, 0, 1000, true, Limits).bTripped) << "no removals, nothing to guard";
}

TEST(SyncPlanner, InverseUndoesInReverseOrderAndJsonValidates) {
    const std::vector<SyncChange> Applied = {{SyncOp::AddToYtm, Sid("a"), Vid("a"), "set", "A", "X"}, {SyncOp::RemoveFromSpotify, Sid("b"), Vid("b"), {}, "B", "Y"}};
    const std::vector<SyncChange> Undo = SyncPlanner::Inverse(Applied);
    ASSERT_EQ(Undo.size(), 2u);
    EXPECT_EQ(Undo[0].Op, SyncOp::AddToSpotify);
    EXPECT_EQ(Undo[1].Op, SyncOp::RemoveFromYtm);
    EXPECT_TRUE(Undo[1].SetVideoId.empty());
    const std::optional<SyncChange> Back = SyncPlanner::ChangeFromJson(SyncPlanner::ToJson(Applied[0]));
    ASSERT_TRUE(Back);
    EXPECT_EQ(Back->VideoId, Vid("a"));
    EXPECT_FALSE(SyncPlanner::ChangeFromJson(nlohmann::json{{"op", "drop_table"}}));
    EXPECT_FALSE(SyncPlanner::ChangeFromJson(nlohmann::json{{"op", "add_ytm"}, {"video_id", "../../x"}}));
}
