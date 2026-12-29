#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>

#include <nlohmann/json.hpp>

#include "engine/Public/Playback/PlaybackReporter.h"
#include "engine/Public/Stream/StreamResolver.h"
#include "tests/engine/InnerTube/LiveSession.h"
#include "tests/engine/InnerTube/ParserCheck.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

// 2.4 mutations against the real account. Each test reads the original state first, changes
// only things it can safely touch (public catalogue items, or a private playlist it creates),
// and puts the original state back in a scope guard, so an assertion failure still reverts.
// When the original state can't be restored exactly (re-liking a song moves it to the top of
// Liked music; re-adding an album or re-subscribing reorders the library), the test skips
// instead of touching it. Run deliberately, one at a time:
//   ctest --preset win-debug-live -R LiveMutations

namespace {
    /** Runs a cleanup on scope exit unless dismissed. Prints what it did, never secrets. */
    class RevertGuard {
    public:
        /**
         * @param InWhat Human-readable description of what the cleanup restores.
         * @param InRevert The cleanup; returns false if it could not restore.
         */
        RevertGuard(std::string InWhat, std::function<bool()> InRevert) : What(std::move(InWhat)), Revert(std::move(InRevert)) {}
        ~RevertGuard() {
            if (!bArmed) {
                return;
            }
            const bool bOk = Revert();
            std::printf("[live] revert %s: %s\n", What.c_str(), bOk ? "done" : "FAILED, fix it by hand");
            EXPECT_TRUE(bOk) << "could not revert " << What;
        }
        RevertGuard(const RevertGuard&) = delete;
        RevertGuard& operator=(const RevertGuard&) = delete;

        /** @brief Arms the guard (the change has been sent). */
        void Arm() { bArmed = true; }
        /** @brief Disarms it (the test already restored the state and checked it). */
        void Dismiss() { bArmed = false; }

    private:
        /** What is restored, for the log line. */
        std::string What;
        /** The cleanup. */
        std::function<bool()> Revert;
        /** Only an armed guard runs. */
        bool bArmed = false;
    };

    const char* LikeName(const LikeStatus Status) {
        switch (Status) {
            case LikeStatus::Indifferent: return "INDIFFERENT";
            case LikeStatus::Like:        return "LIKE";
            case LikeStatus::Dislike:     return "DISLIKE";
        }
        return "?";
    }

    /** The track's current rating for this account (one `next` request). */
    std::optional<LikeStatus> ReadRating(MusicApi& Api, const std::string& VideoId) {
        const auto W = Api.GetWatchNext(VideoId);
        return W ? W->CurrentLike : std::nullopt;
    }

    /** First history row for VideoId, if the history page shows it. */
    std::optional<Track> FindInHistory(const ShelfPage& History, const std::string& VideoId) {
        for (const Shelf& S : History.Shelves) {
            for (const Track& T : S.Tracks) {
                if (T.VideoId == VideoId) {
                    return T;
                }
            }
        }
        return std::nullopt;
    }

    /** True if the history page says there is more history than it shows. */
    bool HasMoreHistory(const ShelfPage& History) {
        if (!History.ContinuationToken.empty()) {
            return true;
        }
        for (const Shelf& S : History.Shelves) {
            if (!S.ContinuationToken.empty()) {
                return true;
            }
        }
        return false;
    }
} // namespace

// 2.4.1: like, dislike and remove-like on a popular public track, ending on its original rating.
TEST(LiveMutations, LIVE_RateTrackLikeDislikeRemoveLike) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 8);
    const std::string VideoId = "kJQP7kiw5Fk";
    const std::optional<LikeStatus> Original = ReadRating(Live->Api, VideoId);
    ASSERT_TRUE(Original.has_value()) << "could not read the current rating";
    std::printf("[live] %s rating before: %s\n", VideoId.c_str(), LikeName(*Original));
    if (*Original == LikeStatus::Like) {
        GTEST_SKIP() << "already liked: un-liking and re-liking would move it in Liked music, so it is left alone";
    }
    RevertGuard Guard("rating of " + VideoId + " to " + LikeName(*Original), [&] { return Live->Api.RateTrack(VideoId, *Original).has_value(); });

    // Visit the other two ratings, then come back to the original one.
    std::vector<LikeStatus> Steps = {LikeStatus::Like};
    Steps.push_back(*Original == LikeStatus::Dislike ? LikeStatus::Indifferent : LikeStatus::Dislike);
    Steps.push_back(*Original);
    std::optional<LikeStatus> Last;
    for (const LikeStatus Step : Steps) {
        Guard.Arm();
        const Result<void> Rated = Live->Api.RateTrack(VideoId, Step);
        ASSERT_TRUE(Rated) << LikeName(Step) << ": " << Rated.error().ToString();
        Last = ReadRating(Live->Api, VideoId);
        ASSERT_TRUE(Last.has_value());
        EXPECT_EQ(*Last, Step) << "after " << LikeName(Step);
    }
    // Only a read-back of the original rating disarms the guard: the EXPECT above doesn't stop
    // the test, so a mismatch on the last step must still leave the revert armed.
    if (Last == *Original) {
        Guard.Dismiss();
    }
    std::printf("[live] %s rating after: %s\n", VideoId.c_str(), LikeName(*Original));
}

// 2.4.2 and 2.4.3: a private playlist the test owns: create, add, move and remove by setVideoId, delete.
TEST(LiveMutations, LIVE_PrivatePlaylistCreateEditDelete) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 10);
    const auto Created = Live->Api.CreatePlaylist("Unrecorded test (safe to delete)", "Created by a live test; it deletes itself.", "PRIVATE");
    ASSERT_TRUE(Created) << Created.error().ToString();
    const std::string Id = *Created;
    std::printf("[live] created private playlist %s\n", Id.c_str());
    RevertGuard Guard("delete playlist " + Id, [&] { return Live->Api.DeletePlaylist(Id).has_value(); });
    Guard.Arm();

    const std::vector<std::string> Songs = {"raBobo3GZYA", "i_Q88T1HI_w", "dc7UCha20yw"};
    std::vector<PlaylistEdit> Adds;
    for (const std::string& S : Songs) {
        Adds.push_back(PlaylistEdit{.Action = PlaylistEdit::Kind::AddVideo, .VideoId = S});
    }
    const Result<void> Added = Live->Api.EditPlaylist(Id, Adds);
    ASSERT_TRUE(Added) << Added.error().ToString();

    const auto After = Live->Api.GetPlaylistFirstPage(Id);
    ASSERT_TRUE(After) << After.error().ToString();
    EXPECT_TRUE(After->bOwned);
    EXPECT_EQ(After->Privacy, "PRIVATE");
    ASSERT_EQ(After->Tracks.size(), 3u);
    for (std::size_t I = 0; I < 3; ++I) {
        EXPECT_EQ(After->Tracks[I].VideoId, Songs[I]);
        ASSERT_FALSE(After->Tracks[I].SetVideoId.empty()) << "setVideoId for entry " << I;
    }
    ParserCheck::ExpectWellFormed(After->Tracks);

    // Move the last entry before the first: order becomes 3, 1, 2.
    const Result<void> Moved = Live->Api.EditPlaylist(Id, {PlaylistEdit{.Action = PlaylistEdit::Kind::MoveBefore,
                                                                        .SetVideoId = After->Tracks[2].SetVideoId,
                                                                        .BeforeSetVideoId = After->Tracks[0].SetVideoId}});
    ASSERT_TRUE(Moved) << Moved.error().ToString();
    const auto Reordered = Live->Api.GetPlaylistFirstPage(Id);
    ASSERT_TRUE(Reordered) << Reordered.error().ToString();
    ASSERT_EQ(Reordered->Tracks.size(), 3u);
    EXPECT_EQ(Reordered->Tracks[0].VideoId, Songs[2]);
    EXPECT_EQ(Reordered->Tracks[1].VideoId, Songs[0]);
    EXPECT_EQ(Reordered->Tracks[2].VideoId, Songs[1]);

    // Remove the middle entry by its setVideoId.
    const Track& Middle = Reordered->Tracks[1];
    const Result<void> Removed = Live->Api.EditPlaylist(Id, {PlaylistEdit{.Action = PlaylistEdit::Kind::RemoveVideo, .VideoId = Middle.VideoId, .SetVideoId = Middle.SetVideoId}});
    ASSERT_TRUE(Removed) << Removed.error().ToString();
    const auto Shorter = Live->Api.GetPlaylistFirstPage(Id);
    ASSERT_TRUE(Shorter) << Shorter.error().ToString();
    ASSERT_EQ(Shorter->Tracks.size(), 2u);
    EXPECT_EQ(Shorter->Tracks[0].VideoId, Songs[2]);
    EXPECT_EQ(Shorter->Tracks[1].VideoId, Songs[1]);

    const Result<void> Deleted = Live->Api.DeletePlaylist(Id);
    ASSERT_TRUE(Deleted) << Deleted.error().ToString();
    Guard.Dismiss();
    std::printf("[live] deleted playlist %s\n", Id.c_str());
    const auto Gone = Live->Api.GetPlaylistFirstPage(Id);
    EXPECT_TRUE(!Gone || Gone->Tracks.empty()) << "the deleted playlist still answers with tracks";
}

// 2.4.4: save a public album to the library and remove it again (the header toggle's likeEndpoint
// on the album's audio playlist).
TEST(LiveMutations, LIVE_AlbumLibraryAddRemove) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 6);
    const std::string AlbumId = "MPREb_dcYZhAh5urI";
    const auto Before = Live->Api.GetAlbum(AlbumId);
    ASSERT_TRUE(Before) << Before.error().ToString();
    ASSERT_FALSE(Before->AudioPlaylistId.empty());
    std::printf("[live] album %s in library before: %s\n", AlbumId.c_str(), Before->bInLibrary ? "yes" : "no");
    if (Before->bInLibrary) {
        GTEST_SKIP() << "already in the library: removing and re-adding would reorder the library, so it is left alone";
    }
    const std::string Target = Before->AudioPlaylistId;
    RevertGuard Guard("remove album " + AlbumId + " from the library", [&] { return Live->Api.RatePlaylist(Target, LikeStatus::Indifferent).has_value(); });
    Guard.Arm();

    const Result<void> Saved = Live->Api.RatePlaylist(Target, LikeStatus::Like);
    ASSERT_TRUE(Saved) << Saved.error().ToString();
    const auto InLibrary = Live->Api.GetAlbum(AlbumId);
    ASSERT_TRUE(InLibrary) << InLibrary.error().ToString();
    EXPECT_TRUE(InLibrary->bInLibrary);

    const Result<void> Unsaved = Live->Api.RatePlaylist(Target, LikeStatus::Indifferent);
    ASSERT_TRUE(Unsaved) << Unsaved.error().ToString();
    const auto After = Live->Api.GetAlbum(AlbumId);
    ASSERT_TRUE(After) << After.error().ToString();
    ASSERT_FALSE(After->bInLibrary) << "still in the library";
    Guard.Dismiss();
    std::printf("[live] album %s in library after: no\n", AlbumId.c_str());
}

// 2.4.5: subscribe to a popular artist and unsubscribe again.
TEST(LiveMutations, LIVE_SubscribeUnsubscribeArtist) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 8);
    const std::string ChannelId = "UCwZEU0wAwIyZb4x5G_KJp2w";
    const auto Before = Live->Api.GetArtist(ChannelId);
    ASSERT_TRUE(Before) << Before.error().ToString();
    std::printf("[live] artist %s subscribed before: %s\n", ChannelId.c_str(), Before->bSubscribed ? "yes" : "no");
    if (Before->bSubscribed) {
        GTEST_SKIP() << "already subscribed: unsubscribing and re-subscribing would reorder subscriptions, so it is left alone";
    }
    // The subscribe button names the channel to subscribe to, which differs from the artist page id.
    const std::string Channel = Before->ChannelId;
    EXPECT_FALSE(Before->SubscribeParams.empty()) << "the subscribe endpoint's params";
    RevertGuard Guard("unsubscribe " + Channel, [&] { return Live->Api.SetSubscribed(Channel, false).has_value(); });
    Guard.Arm();

    const Result<void> Subscribed = Live->Api.SetSubscribed(Channel, true, {}, Before->SubscribeParams);
    ASSERT_TRUE(Subscribed) << Subscribed.error().ToString();
    std::this_thread::sleep_for(3s); // the artist page reflects a subscription a moment later
    const auto During = Live->Api.GetArtist(ChannelId);
    ASSERT_TRUE(During) << During.error().ToString();
    std::printf("[live] artist page says subscribed: %s\n", During->bSubscribed ? "yes" : "no");
    if (!During->bSubscribed) {
        // Second opinion from the library's subscriptions tab, to tell "not applied" from "page lag".
        const auto Subscriptions = Live->Api.GetShelfPage(Pages::BrowseIds::LibrarySubscriptions);
        bool bListed = false;
        if (Subscriptions) {
            for (const Card& C : ParserCheck::AllCards(*Subscriptions)) {
                bListed = bListed || C.BrowseId == ChannelId || C.BrowseId == Channel;
            }
        }
        std::printf("[live] library subscriptions list it: %s\n", bListed ? "yes" : "no");
    }
    EXPECT_TRUE(During->bSubscribed);

    const Result<void> Unsubscribed = Live->Api.SetSubscribed(Channel, false);
    ASSERT_TRUE(Unsubscribed) << Unsubscribed.error().ToString();
    std::this_thread::sleep_for(3s);
    const auto After = Live->Api.GetArtist(ChannelId);
    ASSERT_TRUE(After) << After.error().ToString();
    ASSERT_FALSE(After->bSubscribed) << "still subscribed";
    Guard.Dismiss();
    std::printf("[live] artist %s subscribed after: no\n", ChannelId.c_str());
}

// 2.4.6: remove from history ONLY an entry this test created. It first proves the track is not in
// the history at all (the whole history fits on the page, no continuation), reports one play with
// the playback-stats ping, finds the new entry and removes it with that entry's own token.
// Anything it can't prove (more history than one page, the track already there) skips the test.
TEST(LiveMutations, LIVE_RemoveOwnHistoryEntry) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 10);
    const std::string VideoId = "0125n60K-z8"; // a public album deep cut

    const auto Before = Live->Api.GetShelfPage(Pages::BrowseIds::History);
    ASSERT_TRUE(Before) << Before.error().ToString();
    if (HasMoreHistory(*Before)) {
        GTEST_SKIP() << "history has more pages than one request shows: absence of the track can't be proven";
    }
    if (FindInHistory(*Before, VideoId)) {
        GTEST_SKIP() << "the track is already in the history: removing it would remove a real entry";
    }

    // Report one play, as PlaybackReporter does at the start of a track.
    const auto Config = Live->Client.GetConfig();
    ASSERT_TRUE(Config) << Config.error().ToString();
    const auto Player = Live->Client.Post("player", {{"videoId", VideoId}, {"racyCheckOk", true}, {"contentCheckOk", true}});
    ASSERT_TRUE(Player) << Player.error().ToString();
    const PlayerInfo Info = StreamParsing::ParsePlayerResponse(*Player);
    ASSERT_FALSE(Info.Tracking.PlaybackUrl.empty()) << "no playback tracking URL";
    const PlaybackTracking Tracking = StreamParsing::AttributeTracking(Info.Tracking, "WEB_REMIX", Config->ClientVersion);
    const auto Cpn = PlaybackPings::MakeCpn();
    ASSERT_TRUE(Cpn);

    RevertGuard Guard("remove the test's own history entry for " + VideoId, [&] {
        // Only reached if the test failed after the ping: remove the entry if it is there now.
        const auto Now = Live->Api.GetShelfPage(Pages::BrowseIds::History);
        if (!Now) {
            return false;
        }
        const auto Entry = FindInHistory(*Now, VideoId);
        return !Entry || (!Entry->FeedbackHistoryRemoveToken.empty() && Live->Api.SendFeedback({Entry->FeedbackHistoryRemoveToken}).has_value());
    });
    Guard.Arm();
    const Result<void> Pinged = Live->Client.SendStatsPing(PlaybackPings::BuildPlaybackPing(Tracking.PlaybackUrl, *Cpn));
    ASSERT_TRUE(Pinged) << Pinged.error().ToString();
    std::printf("[live] reported one play of %s\n", VideoId.c_str());

    // History updates a little after the ping: one look after 5 s, one more after 15 s at most.
    std::optional<Track> Entry;
    for (const auto Wait : {5s, 10s}) {
        std::this_thread::sleep_for(Wait);
        const auto Now = Live->Api.GetShelfPage(Pages::BrowseIds::History);
        ASSERT_TRUE(Now) << Now.error().ToString();
        Entry = FindInHistory(*Now, VideoId);
        if (Entry) {
            break;
        }
    }
    ASSERT_TRUE(Entry.has_value()) << "the reported play never showed up in the history";
    ASSERT_FALSE(Entry->FeedbackHistoryRemoveToken.empty());
    const Result<void> Removal = Live->Api.SendFeedback({Entry->FeedbackHistoryRemoveToken});
    ASSERT_TRUE(Removal) << Removal.error().ToString();

    // The removal also lands with a lag (the first run, 2026-11-26, still saw the entry right
    // after a successful feedback call, and it was gone a minute later): look after 5 s and 20 s.
    bool bGone = false;
    for (const auto Wait : {5s, 15s}) {
        std::this_thread::sleep_for(Wait);
        const auto After = Live->Api.GetShelfPage(Pages::BrowseIds::History);
        ASSERT_TRUE(After) << After.error().ToString();
        bGone = !FindInHistory(*After, VideoId).has_value();
        if (bGone) {
            break;
        }
    }
    ASSERT_TRUE(bGone) << "the entry is still in the history 20 s after its removal";
    Guard.Dismiss();
    std::printf("[live] removed the test's own history entry for %s\n", VideoId.c_str());
}
