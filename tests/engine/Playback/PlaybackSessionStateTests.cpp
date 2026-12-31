#include <gtest/gtest.h>

#include <chrono>

#include "engine/Public/Playback/PlaybackSessionState.h"

// ROADMAP 14.3.1 (ADR-0330): the media session's view of a PlaybackSnapshot.

using namespace unsignedhx;

namespace {
    PlaybackSnapshot Loaded(const PlayerState State) {
        PlaybackSnapshot S;
        QueueItem Item;
        Item.ItemId = 7;
        Item.Song.VideoId = "aaaaaaaaaaa";
        Item.Song.Title = "Song";
        Item.Song.Artists = {{"UC1", "Artist A"}, {"", ""}, {"", "Artist B"}};
        Item.Song.Album = {"MPREb_1", "Album"};
        Item.Song.ThumbnailUrl = "https://lh3.googleusercontent.com/x=w60-h60";
        Item.Song.DurationSeconds = 200;
        S.Current = Item;
        S.State = State;
        S.Position = std::chrono::milliseconds{12'000};
        S.Duration = std::chrono::milliseconds{201'500};
        return S;
    }
} // namespace

TEST(PlaybackSessionState, NothingLoadedIsClosed) {
    const PlaybackSessionState S = PlaybackSessionState::FromSnapshot(PlaybackSnapshot{}, true, true);
    EXPECT_EQ(S.PlaybackStatus, PlaybackSessionState::Status::Closed);
    EXPECT_FALSE(S.HasTrack());
    EXPECT_FALSE(S.WantsPlayback());
    EXPECT_FALSE(S.CanSeek());
    EXPECT_TRUE(S.Title.empty());
}

TEST(PlaybackSessionState, MapsTheTrack) {
    const PlaybackSessionState S = PlaybackSessionState::FromSnapshot(Loaded(PlayerState::Playing), true, true);
    EXPECT_EQ(S.PlaybackStatus, PlaybackSessionState::Status::Playing);
    EXPECT_EQ(S.VideoId, "aaaaaaaaaaa");
    EXPECT_EQ(S.ItemId, 7u);
    EXPECT_EQ(S.Title, "Song");
    EXPECT_EQ(S.Artist, "Artist A, Artist B") << "empty credits are skipped";
    EXPECT_EQ(S.Album, "Album");
    EXPECT_EQ(S.ArtworkUrl, "https://lh3.googleusercontent.com/x=w60-h60");
    EXPECT_EQ(S.PositionMs, 12'000);
    EXPECT_EQ(S.DurationMs, 201'500) << "the stream's own length wins";
    EXPECT_TRUE(S.bLiked);
    EXPECT_TRUE(S.bHasNext);
    EXPECT_TRUE(S.IsPlaying());
    EXPECT_TRUE(S.CanSeek());
}

TEST(PlaybackSessionState, StatusFollowsThePlayerState) {
    using St = PlaybackSessionState::Status;
    const struct {
        PlayerState In;
        St Out;
        bool bWants;
    } Cases[] = {
        {PlayerState::Idle, St::Stopped, false},    {PlayerState::Loading, St::Changing, true}, {PlayerState::Buffering, St::Changing, true},
        {PlayerState::Playing, St::Playing, true},  {PlayerState::Paused, St::Paused, false},   {PlayerState::Ended, St::Stopped, false},
        {PlayerState::Error, St::Stopped, false},
    };
    for (const auto& Case : Cases) {
        const PlaybackSessionState S = PlaybackSessionState::FromSnapshot(Loaded(Case.In), false, false);
        EXPECT_EQ(S.PlaybackStatus, Case.Out) << PlayerStateName(Case.In);
        EXPECT_EQ(S.WantsPlayback(), Case.bWants) << PlayerStateName(Case.In) << ": the locks follow this (14.3.5)";
        EXPECT_EQ(S.Raw, Case.In);
    }
}

TEST(PlaybackSessionState, LengthFallsBackToTheTrackAndPositionIsClamped) {
    PlaybackSnapshot Snap = Loaded(PlayerState::Loading);
    Snap.Duration = std::chrono::milliseconds{0}; // the stream isn't open yet
    Snap.Position = std::chrono::milliseconds{900'000};
    PlaybackSessionState S = PlaybackSessionState::FromSnapshot(Snap, false, false);
    EXPECT_EQ(S.DurationMs, 200'000);
    EXPECT_EQ(S.PositionMs, 200'000);
    Snap.Current->Song.DurationSeconds = 0;
    Snap.Position = std::chrono::milliseconds{-5};
    S = PlaybackSessionState::FromSnapshot(Snap, false, false);
    EXPECT_EQ(S.DurationMs, 0);
    EXPECT_EQ(S.PositionMs, 0);
    EXPECT_FALSE(S.CanSeek()) << "no length, no seek bar";
}

TEST(PlaybackSessionState, CarriesTheLastError) {
    PlaybackSnapshot Snap = Loaded(PlayerState::Error);
    Snap.LastError = "This song isn't available";
    EXPECT_EQ(PlaybackSessionState::FromSnapshot(Snap, false, false).Error, "This song isn't available");
}
