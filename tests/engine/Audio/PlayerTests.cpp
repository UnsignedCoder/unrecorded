#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include "tests/common/TestTempDir.h"
#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/PeakLimiter.h"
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
        auto D = CreatePlatformDecoder(std::make_shared<FileByteSource>(Tone(Seconds)));
        return D ? std::move(*D) : nullptr;
    }

#if defined(__ANDROID__)
    /**
     * How many times faster than real time the platform decoder runs, measured once on the 5 s tone.
     * The real-time tests below need a decoder that stays well ahead of the device.
     */
    double DecoderSpeed() {
        static const double Speed = [] {
            std::unique_ptr<IAudioDecoder> D = Decoder(5.0);
            if (!D) {
                return 0.0;
            }
            std::vector<float> Pcm;
            const auto Start = std::chrono::steady_clock::now();
            std::size_t Frames = 0;
            for (Result<std::size_t> Got = D->DecodeNext(Pcm); Got && *Got > 0; Got = D->DecodeNext(Pcm)) {
                Frames += *Got;
                Pcm.clear();
            }
            const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
            const double AudioMs = Frames * 1000.0 / std::max(1u, D->GetFormat().SampleRate);
            return Ms > 0.0 ? AudioMs / Ms : 0.0;
        }();
        return Speed;
    }
#endif
} // namespace

/**
 * Skips a real-time test when the platform decoder is too slow for it. Only on Android: the API 30
 * x86_64 emulator's AAC decoder runs at about 1.3x real time on a busy host, which no null device
 * can play without underruns. Windows and a real phone must keep up, so they never skip.
 */
#if defined(__ANDROID__)
#define YTM_SKIP_IF_DECODER_TOO_SLOW()                                                                                        \
    do {                                                                                                                      \
        if (const double Speed = DecoderSpeed(); Speed < 3.0) {                                                               \
            GTEST_SKIP() << "the platform AAC decoder runs at " << Speed << "x real time here; the real-time Player tests " \
                            "need 3x (slow emulator codec, see TESTING.md)";                                                  \
        }                                                                                                                     \
    } while (false)
#else
#define YTM_SKIP_IF_DECODER_TOO_SLOW() \
    do {                               \
    } while (false)
#endif

namespace {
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
    // Declared before the player: its destructor stops it and reports Stopped through the callback.
    std::mutex Mutex;
    std::vector<PlayerState> Seen;
    Player P(PlayerOptions{.bNullOutput = true});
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
    // Two players side by side: rate 1.02 must gain 2% of media time over rate 1.0 for the same
    // device output. Both are driven by hand with exactly the same number of output frames, so
    // the comparison doesn't depend on when two null-backend threads happened to start or were
    // sampled (that version was flaky under load).
    (void)Tone(5.0); // encode before anything is timed
    Player Normal(PlayerOptions{.bManualOutput = true});
    Player Fast(PlayerOptions{.bManualOutput = true});
    ASSERT_TRUE(Normal.Load(Decoder(5.0)));
    ASSERT_TRUE(Fast.Load(Decoder(5.0)));
    Fast.SetPlaybackRate(1.02);
    // Not playing yet, so RenderAudio would consume nothing: let the decode threads fill the
    // rings (2 s each, more than the 2 s x 1.02 rendered below) before the clocks start.
    std::this_thread::sleep_for(300ms);
    Normal.Play();
    Fast.Play();
    std::vector<float> Out(441 * 2);
    for (int I = 0; I < 200; ++I) { // 88200 output frames each
        Normal.RenderAudio(Out.data(), 441);
        Fast.RenderAudio(Out.data(), 441);
        if (I % 10 == 9) {
            std::this_thread::sleep_for(1ms); // let the decode threads keep the rings topped up
        }
    }
    // No underrun on either: every rendered frame came from the track, so the clocks saw the same output.
    EXPECT_EQ(Normal.GetUnderrunCount(), 0u);
    EXPECT_EQ(Fast.GetUnderrunCount(), 0u);
    const double N = static_cast<double>(Normal.GetPosition().count());
    const double F = static_cast<double>(Fast.GetPosition().count());
    ASSERT_GT(N, 1500.0);
    EXPECT_NEAR(F / N, 1.02, 0.002) << "normal " << N << "ms, fast " << F << "ms";
    Normal.Stop();
    Fast.Stop();
}

TEST(Player, GaplessHandOverSwitchesClockAndFiresTrackChanged) {
    YTM_SKIP_IF_DECODER_TOO_SLOW();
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
    YTM_SKIP_IF_DECODER_TOO_SLOW();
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

namespace {
    /** A loud, synthetic decoder: a 100 Hz square wave at +0.9 left and -0.7 right (no file, no Media Foundation). */
    class LoudSquareDecoder final : public IAudioDecoder {
    public:
        PcmFormat GetFormat() const override { return {44100, 2}; }
        std::chrono::milliseconds GetDuration() const override { return 3000ms; }
        Result<std::size_t> DecodeNext(std::vector<float>& Out) override {
            if (Frame >= 3 * 44100) {
                return std::size_t{0};
            }
            constexpr std::size_t Block = 1024;
            for (std::size_t I = 0; I < Block; ++I, ++Frame) {
                const float Sign = (Frame / 220) % 2 == 0 ? 1.0f : -1.0f;
                Out.push_back(0.9f * Sign);
                Out.push_back(-0.7f * Sign);
            }
            return Block;
        }
        Result<std::chrono::milliseconds> Seek(const std::chrono::milliseconds Position) override {
            Frame = static_cast<std::size_t>(Position.count()) * 44;
            return Position;
        }

    private:
        std::size_t Frame = 0;
    };
} // namespace

TEST(Player, LoudnessBoostIsLimitedBelowFullScaleWithoutClippingTheWaveform) {
    // ADR-0235: a quiet-rated track gets up to +6 dB; peaks of 0.9 became 1.8 and clipped in the device.
    Player P(PlayerOptions{.bManualOutput = true});
    ASSERT_TRUE(P.Load(std::make_unique<LoudSquareDecoder>()));
    P.SetTrackLoudnessDb(-6.0f); // +6 dB
    P.Play();
    std::vector<float> Out(512 * 2);
    float Max = 0.0f;
    int Checked = 0;
    const auto Deadline = std::chrono::steady_clock::now() + 5s;
    while (Checked < 2000 && std::chrono::steady_clock::now() < Deadline) {
        P.RenderAudio(Out.data(), 512);
        for (std::size_t F = 0; F < 512; ++F) {
            const float L = Out[F * 2];
            const float R = Out[F * 2 + 1];
            Max = std::max({Max, std::fabs(L), std::fabs(R)});
            if (std::fabs(L) > 0.5f) {
                // One gain for both channels: the 9:7 ratio survives (a hard clip would make it 1:1).
                EXPECT_NEAR(R / L, -0.7f / 0.9f, 1e-4f);
                ++Checked;
            }
        }
        if (Checked == 0) {
            std::this_thread::sleep_for(5ms); // the decode thread is still filling the ring
        }
    }
    ASSERT_GT(Checked, 0) << "no audio came out";
    EXPECT_LE(Max, PeakLimiter::DefaultCeiling + 1e-6f) << "the device would clip";
    EXPECT_GT(Max, 0.9f) << "limited to the ceiling, not turned down wholesale";
    P.Stop();
}

namespace {
    /** A 0.5 square wave with a NaN, an Inf and a -Inf in every 1024 samples (a broken or hostile decode). */
    class NonFiniteDecoder final : public IAudioDecoder {
    public:
        PcmFormat GetFormat() const override { return {44100, 2}; }
        std::chrono::milliseconds GetDuration() const override { return 2000ms; }
        Result<std::size_t> DecodeNext(std::vector<float>& Out) override {
            if (Frame >= 2 * 44100) {
                return std::size_t{0};
            }
            constexpr std::size_t Block = 1024;
            for (std::size_t I = 0; I < Block * 2; ++I) {
                const std::size_t N = Frame * 2 + I;
                // Sparse: the resampler's cubic interpolation spreads each one over its neighbours.
                Out.push_back(N % 1024 == 101 ? std::numeric_limits<float>::quiet_NaN()
                              : N % 1024 == 400 ? std::numeric_limits<float>::infinity()
                              : N % 1024 == 777 ? -std::numeric_limits<float>::infinity()
                              : ((N / 440) % 2 == 0 ? 0.5f : -0.5f));
            }
            Frame += Block;
            return Block;
        }
        Result<std::chrono::milliseconds> Seek(const std::chrono::milliseconds Position) override { return Position; }

    private:
        std::size_t Frame = 0;
    };
} // namespace

TEST(Player, NonFiniteSamplesVolumeLoudnessAndRateNeverReachTheDevice) {
    // ADR-0235 (R-06, R-07): NaN or Inf handed to a device can come out as full-scale noise, and
    // std::clamp passes a NaN through, so the setters' clamps alone didn't stop one.
    Player P(PlayerOptions{.bManualOutput = true});
    P.SetVolume(std::numeric_limits<float>::quiet_NaN());
    EXPECT_EQ(P.GetVolume(), 0.0f);
    P.SetPlaybackRate(std::numeric_limits<double>::quiet_NaN());
    EXPECT_EQ(P.GetPlaybackRate(), 1.0);
    P.SetVolume(1.0f);
    P.SetTrackLoudnessDb(std::numeric_limits<float>::quiet_NaN()); // treated as "no normalisation"
    ASSERT_TRUE(P.Load(std::make_unique<NonFiniteDecoder>()));
    P.Play();
    std::vector<float> Out(512 * 2);
    int Audible = 0;
    const auto Deadline = std::chrono::steady_clock::now() + 5s;
    while (Audible < 2000 && std::chrono::steady_clock::now() < Deadline) {
        P.RenderAudio(Out.data(), 512);
        for (const float S : Out) {
            ASSERT_TRUE(std::isfinite(S)) << "a non-finite sample reached the device";
            ASSERT_LE(std::fabs(S), 1.0f);
            Audible += std::fabs(S) > 0.25f ? 1 : 0;
        }
        if (Audible == 0) {
            std::this_thread::sleep_for(5ms);
        }
    }
    EXPECT_GT(Audible, 0) << "the finite samples still play (at unity loudness gain)";
    P.SetTrackLoudnessDb(std::numeric_limits<float>::infinity());
    P.RenderAudio(Out.data(), 512);
    for (const float S : Out) {
        ASSERT_TRUE(std::isfinite(S));
    }
    P.Stop();
}

namespace {
    /** A constant level on both channels; reports DeclaredMs as its duration but decodes ActualMs. */
    class LevelDecoder final : public IAudioDecoder {
    public:
        LevelDecoder(const float InLevel, const long long InDeclaredMs, const long long InActualMs)
            : Level(InLevel), DeclaredMs(InDeclaredMs), ActualFrames(static_cast<std::size_t>(InActualMs) * 441 / 10) {}
        PcmFormat GetFormat() const override { return {44100, 2}; }
        std::chrono::milliseconds GetDuration() const override { return std::chrono::milliseconds{DeclaredMs}; }
        Result<std::size_t> DecodeNext(std::vector<float>& Out) override {
            const std::size_t Block = std::min<std::size_t>(1024, ActualFrames - std::min(Frame, ActualFrames));
            Out.insert(Out.end(), Block * 2, Level);
            Frame += Block;
            return Block;
        }
        Result<std::chrono::milliseconds> Seek(const std::chrono::milliseconds Position) override {
            Frame = static_cast<std::size_t>(Position.count()) * 441 / 10;
            return Position;
        }

    private:
        float Level;
        long long DeclaredMs;
        std::size_t ActualFrames;
        std::size_t Frame = 0;
    };

    /** Renders Ms of audio in 10 ms blocks and returns the last block's first sample. */
    float RenderFor(Player& P, const int Ms) {
        std::vector<float> Out(441 * 2);
        for (int I = 0; I < Ms / 10; ++I) {
            P.RenderAudio(Out.data(), 441);
            std::this_thread::sleep_for(1ms); // let the decode thread keep the ring topped up
        }
        return Out[0];
    }
} // namespace

TEST(Player, ACrossfadeQueuedPastTheDeclaredEndStillFadesTheNextTrackIn) {
    // The fade length was Total - FramesWritten, which wrapped to ~2^64 when the decoder had
    // already written more than its declared duration: the next track then played at ~0 gain
    // until the old one ran out, and its opening was lost.
    Player P(PlayerOptions{.bManualOutput = true, .BufferLength = 250ms});
    std::atomic<int> Changes{0};
    P.SetTrackChangedCallback([&] { ++Changes; });
    P.SetCrossfade(200ms);
    ASSERT_TRUE(P.Load(std::make_unique<LevelDecoder>(0.5f, 500, 6000))); // says 0.5 s, plays 6 s
    P.Play();
    EXPECT_NEAR(RenderFor(P, 1000), 0.5f, 1e-3f);
    ASSERT_TRUE(P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 6000, 6000)));
    // Ring (250 ms) + fade (200 ms) + slack, long before the old track's real end at 6 s.
    EXPECT_NEAR(RenderFor(P, 1000), 0.25f, 1e-3f) << "the next track is faded in over the set length";
    EXPECT_EQ(Changes.load(), 1);
    EXPECT_LT(P.GetPosition().count(), 1000) << "the clock follows the new track";
    P.Stop();
}

TEST(Player, TheClockMovesStraightToTheSeekTargetAndOnlyForward) {
    // The seek's base used to be stored by the decode thread while the callback stored the frame
    // count, and GetPosition read the two separately: a reader could pair the new base with the
    // old frames (a position that never existed, then a jump back). Both now change together.
    Player P(PlayerOptions{.bManualOutput = true, .BufferLength = 250ms});
    ASSERT_TRUE(P.Load(std::make_unique<LevelDecoder>(0.5f, 10000, 10000)));
    P.Play();
    RenderFor(P, 300);
    std::atomic<bool> bStop{false};
    std::atomic<int> Backwards{0};
    std::thread Reader([&] {
        long long Previous = -1;
        while (!bStop.load()) {
            const long long Ms = P.GetPosition().count();
            if (Ms >= 5000) {
                Backwards += (Previous >= 5000 && Ms < Previous) ? 1 : 0;
                Previous = Ms;
            }
        }
    });
    P.Seek(5000ms);
    const auto Deadline = std::chrono::steady_clock::now() + 5s;
    while (P.GetPosition().count() < 5000 && std::chrono::steady_clock::now() < Deadline) {
        RenderFor(P, 10);
    }
    EXPECT_LT(P.GetPosition().count(), 5100) << "the clock restarts at the target, not target + old frames";
    RenderFor(P, 200);
    bStop.store(true);
    Reader.join();
    EXPECT_GE(P.GetPosition().count(), 5150);
    EXPECT_LE(P.GetPosition().count(), 5300);
    EXPECT_EQ(Backwards.load(), 0);
    P.Stop();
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

// --- Gapless / crossfade edge cases (ADR-0247) ---

namespace {
    /** Renders 10 ms blocks until Done() (at most MaxMs). @return Done(). */
    template <typename Predicate>
    bool RenderUntil(Player& P, Predicate Done, const int MaxMs = 5000) {
        std::vector<float> Out(441 * 2);
        for (int I = 0; I < MaxMs / 10 && !Done(); ++I) {
            P.RenderAudio(Out.data(), 441);
            std::this_thread::sleep_for(1ms);
        }
        return Done();
    }

    /** A manual-output player with a short ring, counting TrackChanged. */
    struct FadeRig {
        Player P{PlayerOptions{.bManualOutput = true, .BufferLength = 250ms}};
        std::atomic<int> Changes{0};
        FadeRig() { P.SetTrackChangedCallback([this] { ++Changes; }); }
        bool UntilChanged(const int Count = 1) { return RenderUntil(P, [&] { return Changes.load() >= Count; }); }
        /** Renders until the callback crosses the first boundary (no decode-thread lag, unlike Changes). */
        bool UntilAudible() { return RenderUntil(P, [&] { return P.GetHandOverPosition() > 0ms; }); }
    };
} // namespace

TEST(Player, TheFadeIsCappedAtHalfTheShorterTrackAndFollowsTheEqualPowerCurve) {
    FadeRig R;
    R.P.SetCrossfade(2000ms); // asked for 2 s, but the next song is 0.6 s: 0.3 s
    ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 2000, 2000)));
    ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 600, 600)));
    R.P.Play();
    ASSERT_TRUE(R.UntilAudible());
    EXPECT_NEAR(static_cast<double>(R.P.GetHandOverPosition().count()), 1700.0, 25.0) << "the fade starts 0.3 s before the end, not 2 s";
    ASSERT_TRUE(R.UntilChanged());
    EXPECT_NEAR(static_cast<double>(R.P.GetDuration().count()), 600.0, 1.0) << "the duration is the new track's from the switch";
    // About 45% into the fade: equal power gives 0.5*cos + 0.25*sin = ~0.54; a linear fade would dip to ~0.39.
    ASSERT_TRUE(RenderUntil(R.P, [&] { return R.P.GetPosition() >= 130ms; }));
    ASSERT_LT(R.P.GetPosition(), 145ms);
    const float Mid = RenderFor(R.P, 10);
    EXPECT_GT(Mid, 0.52f);
    EXPECT_LT(Mid, 0.56f);
    EXPECT_NEAR(RenderFor(R.P, 250), 0.25f, 1e-3f) << "after the fade: the new track alone";
    ASSERT_TRUE(RenderUntil(R.P, [&] { return R.P.GetState() == PlayerState::Ended; }));
    EXPECT_EQ(R.Changes.load(), 1);
}

TEST(Player, AQueuedTrackCanBeReplacedOrCancelledOnlyUntilItsFadeStarts) {
    {
        FadeRig R;
        R.P.SetCrossfade(200ms);
        ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 800, 800)));
        ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000)));
        ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.125f, 3000, 3000))) << "replaced before it started";
        EXPECT_TRUE(R.P.HasQueuedNext());
        EXPECT_TRUE(R.P.CancelNext());
        EXPECT_FALSE(R.P.HasQueuedNext());
        R.P.Play();
        ASSERT_TRUE(RenderUntil(R.P, [&] { return R.P.GetState() == PlayerState::Ended; }));
        EXPECT_EQ(R.Changes.load(), 0) << "cancelled: the track just ends";
        EXPECT_FALSE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000))) << "too late once Ended: the controller loads the next one";
    }
    {
        // A fade longer than the 250 ms ring: when it becomes audible the decode thread is still mixing.
        FadeRig R;
        R.P.SetCrossfade(600ms);
        ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 2000, 2000)));
        ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000)));
        R.P.Play();
        ASSERT_TRUE(R.UntilChanged()); // the fade is audible
        const Result<void> Late = R.P.QueueNext(std::make_unique<LevelDecoder>(0.125f, 3000, 3000));
        ASSERT_FALSE(Late);
        EXPECT_EQ(Late.error().Code, ErrorCode::InvalidState);
        EXPECT_FALSE(R.P.CancelNext()) << "mixing: it completes";
        RenderFor(R.P, 1000); // fade over, hand-over done
        EXPECT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.125f, 3000, 3000))) << "the one after can be queued now";
    }
}

TEST(Player, ASeekDuringAnAudibleFadeSeeksTheNewTrackAndDropsTheOldTail) {
    FadeRig R;
    R.P.SetCrossfade(400ms);
    ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 1000, 1000)));
    ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 6000, 6000)));
    R.P.Play();
    ASSERT_TRUE(R.UntilChanged());
    R.P.Seek(2000ms); // the user sees the new track and seeks in it
    EXPECT_NEAR(RenderFor(R.P, 100), 0.25f, 1e-3f) << "the new track alone: the old tail is gone";
    EXPECT_NEAR(static_cast<double>(R.P.GetPosition().count()), 2100.0, 40.0);
    EXPECT_NEAR(static_cast<double>(R.P.GetDuration().count()), 6000.0, 1.0);
    RenderFor(R.P, 500);
    EXPECT_EQ(R.Changes.load(), 1) << "no second switch";
}

TEST(Player, ASeekBeforeTheFadeIsAudibleSeeksTheOldTrackAndTheFadeComesAgain) {
    FadeRig R;
    R.P.SetCrossfade(200ms);
    ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 1000, 1000)));
    ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000)));
    R.P.Play();
    ASSERT_TRUE(RenderUntil(R.P, [&] { return R.P.GetPosition() >= 650ms; }));
    std::this_thread::sleep_for(50ms); // the decode thread fills the 250 ms ring: the fade (from 800 ms) is written, not heard
    ASSERT_EQ(R.Changes.load(), 0);
    R.P.Seek(100ms);
    EXPECT_NEAR(RenderFor(R.P, 100), 0.5f, 1e-3f) << "the old track, unmixed";
    EXPECT_NEAR(static_cast<double>(R.P.GetPosition().count()), 200.0, 40.0);
    EXPECT_NEAR(static_cast<double>(R.P.GetDuration().count()), 1000.0, 1.0);
    EXPECT_EQ(R.Changes.load(), 0);
    ASSERT_TRUE(R.UntilChanged());
    EXPECT_NEAR(static_cast<double>(R.P.GetHandOverPosition().count()), 800.0, 25.0) << "the fade starts over at its place";
    EXPECT_LT(R.P.GetPosition().count(), 100) << "and the next track from its beginning";
}

TEST(Player, PauseMidFadeFreezesBothTracksAndPlayFinishesTheFade) {
    FadeRig R;
    R.P.SetCrossfade(400ms);
    ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 1000, 1000)));
    ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000)));
    R.P.Play();
    ASSERT_TRUE(R.UntilChanged());
    RenderFor(R.P, 100);
    R.P.Pause();
    const auto Frozen = R.P.GetPosition();
    EXPECT_EQ(RenderFor(R.P, 200), 0.0f) << "paused: silence";
    EXPECT_EQ(R.P.GetPosition(), Frozen);
    R.P.Play();
    EXPECT_NEAR(RenderFor(R.P, 500), 0.25f, 1e-3f) << "the fade finished after the pause";
    EXPECT_EQ(R.Changes.load(), 1);
}

TEST(Player, EachTrackKeepsItsOwnLoudnessGainAcrossTheSwitch) {
    // Gapless: A at -6 dB gain, B at +6 dB; the gain changes where B starts.
    FadeRig R;
    R.P.SetTrackLoudnessDb(6.0f); // loud: x0.501
    ASSERT_TRUE(R.P.Load(std::make_unique<LevelDecoder>(0.5f, 600, 600)));
    ASSERT_TRUE(R.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000), -6.0f)); // quiet: x1.995
    R.P.Play();
    EXPECT_NEAR(RenderFor(R.P, 200), 0.5f * 0.5012f, 2e-3f);
    ASSERT_TRUE(R.UntilAudible());
    EXPECT_NEAR(RenderFor(R.P, 100), 0.25f * 1.9953f, 2e-3f);

    // Crossfaded: the old track keeps its own level through the fade (it isn't boosted by the new gain).
    FadeRig X;
    X.P.SetCrossfade(300ms);
    X.P.SetTrackLoudnessDb(6.0f);
    ASSERT_TRUE(X.P.Load(std::make_unique<LevelDecoder>(0.5f, 1000, 1000)));
    ASSERT_TRUE(X.P.QueueNext(std::make_unique<LevelDecoder>(0.25f, 3000, 3000), -6.0f));
    X.P.Play();
    ASSERT_TRUE(X.UntilAudible());
    EXPECT_LT(RenderFor(X.P, 10), 0.35f) << "fade start: about the old track's 0.25, not 0.5 x 2";
    EXPECT_NEAR(RenderFor(X.P, 400), 0.25f * 1.9953f, 2e-3f);
}
