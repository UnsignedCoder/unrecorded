#include <gtest/gtest.h>

#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "tests/common/TestTempDir.h"
#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Player.h"
#include "AacTestFile.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::filesystem::path Tone(const double Seconds) {
        const auto Path = Testing::TestTempDir("ytm-audio-tests") / ("tone_" + std::to_string(static_cast<int>(Seconds * 1000)) + ".m4a");
        if (!std::filesystem::exists(Path)) {
            std::filesystem::create_directories(Path.parent_path());
            Testing::WriteSineM4a(Path, Seconds, 440.0, 660.0);
        }
        return Path;
    }

    std::unique_ptr<IAudioDecoder> Decoder(const double Seconds) {
        auto D = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(Tone(Seconds)));
        return D ? std::move(*D) : nullptr;
    }

    bool WaitFor(const Player& P, const PlayerState Wanted, const std::chrono::milliseconds Timeout) {
        const auto Deadline = std::chrono::steady_clock::now() + Timeout;
        while (std::chrono::steady_clock::now() < Deadline) {
            if (P.GetState() == Wanted) { return true; }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }
} // namespace

TEST(Player, PlaysToTheEndWithCorrectStateSequenceAndNoUnderruns) {
    Player P(PlayerOptions{.bNullOutput = true});
    std::mutex Mutex;
    std::vector<PlayerState> Seen;
    P.SetStateCallback([&](PlayerState S) { std::scoped_lock Lock(Mutex); Seen.push_back(S); });

    ASSERT_TRUE(P.Load(Decoder(1.5)));
    P.Play();
    ASSERT_TRUE(WaitFor(P, PlayerState::Ended, 5s)) << "state: " << PlayerStateName(P.GetState());
    EXPECT_NEAR(static_cast<double>(P.GetPosition().count()), 1500.0, 60.0);
    EXPECT_EQ(P.GetUnderrunCount(), 0u);
    std::scoped_lock Lock(Mutex);
    const std::vector<PlayerState> Expected = {PlayerState::Loading, PlayerState::Buffering, PlayerState::Playing, PlayerState::Ended};
    EXPECT_EQ(Seen, Expected);
}

TEST(Player, PauseFreezesTheClockAndPlayResumes) {
    Player P(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(P.Load(Decoder(5.0)));
    P.Play();
    std::this_thread::sleep_for(300ms);
    P.Pause();
    std::this_thread::sleep_for(30ms); // let the in-flight callback finish
    const auto Frozen = P.GetPosition();
    EXPECT_GT(Frozen.count(), 150);
    std::this_thread::sleep_for(300ms);
    EXPECT_NEAR(static_cast<double>(P.GetPosition().count()), static_cast<double>(Frozen.count()), 15.0);
    P.Play();
    std::this_thread::sleep_for(200ms);
    EXPECT_GT(P.GetPosition().count(), Frozen.count() + 100);
}

TEST(Player, SeekMovesTheClockAccurately) {
    Player P(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(P.Load(Decoder(5.0)));
    P.Play();
    std::this_thread::sleep_for(100ms);
    P.Seek(3000ms);
    std::this_thread::sleep_for(250ms);
    // ~3000 + time played since the seek completed (generous bound for scheduler jitter).
    const auto Pos = P.GetPosition().count();
    EXPECT_GE(Pos, 3050);
    EXPECT_LE(Pos, 3350);
}

TEST(Player, SwitchingTheOutputDeviceMidTrackKeepsPlayingWithoutLosingTime) {
    Player P(PlayerOptions{.bNullOutput = true});
    P.SetOutputDevice("not-loaded-yet"); // no device open: only remembered
    EXPECT_EQ(P.GetOutputDevice(), "not-loaded-yet");
    ASSERT_TRUE(P.Load(Decoder(5.0)));
    P.Play();
    std::this_thread::sleep_for(300ms);
    const auto Before = P.GetPosition();
    P.SetOutputDevice(""); // reopen on the (null) system default while playing
    EXPECT_EQ(P.GetOutputDevice(), "");
    EXPECT_EQ(P.GetState(), PlayerState::Playing);
    std::this_thread::sleep_for(300ms);
    // The clock carries on from where it was (no restart at 0, no jump ahead).
    EXPECT_GT(P.GetPosition().count(), Before.count() + 150);
    EXPECT_LT(P.GetPosition().count(), Before.count() + 600);
    EXPECT_EQ(P.GetUnderrunCount(), 0u);
}

TEST(Player, PlaybackRateSpeedsUpTheMediaClock) {
    // Two players side by side: rate 1.02 must gain ~2% of media time over rate 1.0.
    Player Normal(PlayerOptions{.bNullOutput = true});
    Player Fast(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(Normal.Load(Decoder(5.0)));
    ASSERT_TRUE(Fast.Load(Decoder(5.0)));
    Fast.SetPlaybackRate(1.02);
    Normal.Play();
    Fast.Play();
    std::this_thread::sleep_for(2500ms);
    const double N = static_cast<double>(Normal.GetPosition().count());
    const double F = static_cast<double>(Fast.GetPosition().count());
    ASSERT_GT(N, 1500.0);
    EXPECT_NEAR(F / N, 1.02, 0.006) << "normal " << N << "ms, fast " << F << "ms";
    EXPECT_EQ(Fast.GetUnderrunCount(), 0u);
}

TEST(Player, GaplessHandOverSwitchesClockAndFiresTrackChanged) {
    Player P(PlayerOptions{.bNullOutput = true});
    std::atomic<int> Changes{0};
    P.SetTrackChangedCallback([&] { ++Changes; });
    ASSERT_TRUE(P.Load(Decoder(1.5)));
    ASSERT_TRUE(P.QueueNext(Decoder(5.0)));
    P.Play();
    std::this_thread::sleep_for(2200ms); // 1.5 s of track 1, then ~0.7 s into track 2
    EXPECT_EQ(Changes.load(), 1);
    EXPECT_EQ(P.GetState(), PlayerState::Playing) << "no Ended between gapless tracks";
    EXPECT_NEAR(static_cast<double>(P.GetPosition().count()), 700.0, 120.0) << "clock restarted at track 2's first sample";
    EXPECT_NEAR(static_cast<double>(P.GetDuration().count()), 5000.0, 60.0) << "duration now reports track 2";
    EXPECT_EQ(P.GetUnderrunCount(), 0u) << "no gap: the device never starved at the boundary";
}

TEST(Player, CrossfadeStartsNextTrackBeforeTheEnd) {
    // Encode the tones first: in a fresh per-process folder (ADR-0214) the encoder would
    // otherwise run inside the timed sequence (it passed before only on tones left in %TEMP%).
    (void)Tone(3.0);
    (void)Tone(5.0);
    Player P(PlayerOptions{.bNullOutput = true});
    std::atomic<int> Changes{0};
    P.SetTrackChangedCallback([&] { ++Changes; });
    P.SetCrossfade(1000ms);
    ASSERT_TRUE(P.Load(Decoder(3.0)));
    ASSERT_TRUE(P.QueueNext(Decoder(5.0)));
    P.Play();
    std::this_thread::sleep_for(2300ms); // the fade begins at ~2.0 s of track 1
    EXPECT_EQ(Changes.load(), 1) << "track 2 became current when the fade started";
    EXPECT_NEAR(static_cast<double>(P.GetPosition().count()), 300.0, 150.0);
    EXPECT_EQ(P.GetUnderrunCount(), 0u);
}

TEST(Player, OutputDeviceEnumerationIsWellFormed) {
    // Machines without audio hardware (CI) may list nothing; whatever is listed must be usable.
    const auto Devices = ListOutputDevices();
    int Defaults = 0;
    for (const auto& D : Devices) {
        EXPECT_FALSE(D.Id.empty());
        EXPECT_FALSE(D.Name.empty());
        Defaults += D.bIsDefault ? 1 : 0;
    }
    if (!Devices.empty()) {
        EXPECT_LE(Defaults, 1);
    }
    // An unknown preferred id falls back to the default instead of failing (null backend here).
    Player P(PlayerOptions{.bNullOutput = true, .DeviceId = "deadbeef"});
    EXPECT_TRUE(P.Load(Decoder(1.5)));
}

TEST(Player, SeekAfterEndRestartsAndVolumeIsClamped) {
    Player P(PlayerOptions{.bNullOutput = true});
    ASSERT_TRUE(P.Load(Decoder(1.5)));
    P.Play();
    ASSERT_TRUE(WaitFor(P, PlayerState::Ended, 5s));
    P.Play(); // replay from the start
    ASSERT_TRUE(WaitFor(P, PlayerState::Playing, 2s));
    std::this_thread::sleep_for(200ms);
    EXPECT_LT(P.GetPosition().count(), 600);
    P.SetVolume(2.0f);
    EXPECT_FLOAT_EQ(P.GetVolume(), 1.0f);
    P.SetVolume(-1.0f);
    EXPECT_FLOAT_EQ(P.GetVolume(), 0.0f);
    P.Stop();
    EXPECT_EQ(P.GetState(), PlayerState::Idle);
}

TEST(Player, ExclusiveIsIgnoredOnTheNullBackend) {
    Player P(PlayerOptions{.bNullOutput = true, .bExclusive = true});
    ASSERT_TRUE(P.Load(Decoder(0.5)));
    P.Play();
    ASSERT_TRUE(WaitFor(P, PlayerState::Ended, 5s));
    EXPECT_FALSE(P.IsExclusive());
}

// Needs real audio hardware (hence LIVE_). Plays half a second of silence: exclusive if the
// device allows it, otherwise the shared fallback. Either way playback must work.
TEST(Player, LIVE_ExclusiveModeOpensOrFallsBackToShared) {
    Player P(PlayerOptions{.bExclusive = true});
    P.SetVolume(0.0f);
    ASSERT_TRUE(P.Load(Decoder(0.5)));
    P.Play();
    ASSERT_TRUE(WaitFor(P, PlayerState::Ended, 5s)) << PlayerStateName(P.GetState());
    std::printf("exclusive: %s\n", P.IsExclusive() ? "yes" : "no (device refused; shared fallback)");
}
