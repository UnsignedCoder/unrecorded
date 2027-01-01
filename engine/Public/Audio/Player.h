#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/AudioTap.h"
#include "engine/Public/Audio/PeakLimiter.h"
#include "engine/Public/Audio/SpscRing.h"
#include "engine/Public/Audio/VariableRateResampler.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Player state machine (docs/engine/AUDIO_PIPELINE.md). */
    enum class PlayerState : std::uint8_t {
        Idle,
        Loading,
        Buffering,
        Playing,
        Paused,
        Ended,
        Error,
    };

    const char* PlayerStateName(PlayerState State);

    /** @brief An audio output device. */
    struct OutputDevice {
        std::string Id;      ///< Opaque, stable for the session (hex of the backend device id)
        std::string Name;    ///< Friendly name ("Speakers (Realtek...)")
        bool bIsDefault = false;
    };

    /** @brief Enumerates playback devices (WASAPI). Empty on failure, and always empty on Android (no picker, ADR-0262). */
    std::vector<OutputDevice> ListOutputDevices();

    /** @brief Output options. */
    struct PlayerOptions {
        /** Use miniaudio's null backend (no audio device): tests and CI. */
        bool bNullOutput = false;
        /**
         * No device at all: nothing calls RenderAudio but the owner, which pulls the output
         * itself (tests that check the samples a device would get). Overrides bNullOutput.
         */
        bool bManualOutput = false;
        /** Device Id from ListOutputDevices(); empty = system default (follows default-device changes). Ignored on Android. */
        std::string DeviceId;
        /**
         * WASAPI exclusive mode (plan 4.3.4): output that bypasses the Windows mixer; other
         * apps go silent while it plays. Bit-exact only when the device runs at the track's
         * format and volume x loudness gain is 1: otherwise miniaudio converts to the device
         * format and the callback scales the samples. Falls back to shared mode (and logs it)
         * if the device refuses. Exclusive streams don't follow default-device changes. Ignored on Android.
         */
        bool bExclusive = false;
        /** Ring buffer size (the jitter buffer). 2s matches the Jam doc §10.3. */
        std::chrono::milliseconds BufferLength{2000};
        /**
         * Asked on the caller's thread right before a real output stream opens or restarts (not
         * for the null or manual outputs); false keeps it closed and the load fails as
         * DeviceError. Null = always allowed. Android sets it so the AAudio stream opens only
         * once the media service is in the foreground (ADR-0331); it may block a few seconds.
         */
        std::function<bool()> OutputGate;
    };

    /**
     * @brief Plays one track at a time: decode thread → SpscRing → miniaudio (WASAPI) callback.
     *
     * Threads:
     * - **caller** (engine worker): Load/Play/Pause/Seek/Stop. Returns quickly.
     * - **decode thread** (owned): pulls PCM from the decoder into the ring and handles seeks.
     * - **audio callback** (miniaudio, real-time): reads the ring, applies volume and loudness
     *   gain through the limiter, counts frames. No locks, allocation or logging there.
     *
     * Position is sample-accurate media time: the base position of the last seek (or track
     * boundary) plus the source frames the callback's resampler has consumed since then (at a
     * playback rate other than 1 this differs from the frames handed to the device). The lyrics
     * sync (P8) and the Jam drift controller (P10) read this clock.
     *
     * Gapless and crossfade (ADR-0247): the playback controller pre-loads the queue's next track
     * with QueueNext; the decode thread mixes it in (equal-power) or appends it, and the clock,
     * duration, loudness gain and TrackChanged switch at the sample where it becomes audible.
     */
    class Player {
    public:
        using StateCallback = std::function<void(PlayerState)>;

        explicit Player(PlayerOptions InOptions = {});
        ~Player();

        Player(const Player&) = delete;
        Player& operator=(const Player&) = delete;

        /** @brief Opens a track and starts buffering. Doesn't start output until Play(). */
        Result<void> Load(std::unique_ptr<IAudioDecoder> Decoder);

        /**
         * @brief Queues the track that follows the current one (gapless / crossfade).
         *
         * The decode thread starts writing it into the buffer as soon as the current track's
         * data ends (or, with crossfade, the fade length before the end). The position clock,
         * duration, loudness gain and the TrackChanged callback switch at the exact sample where
         * it becomes audible. A track queued earlier and not yet started is replaced.
         * Must have the same sample rate and channel count as the current track.
         * @param LoudnessDb The next track's loudness for normalisation (as SetTrackLoudnessDb);
         *        none keeps the current gain.
         * @return InvalidState once the transition has started (fade begun, or the hand-over
         *         written and not yet audible) or the track has ended; InvalidArgument for a
         *         different PCM format. Either way the current track plays on and ends normally.
         */
        Result<void> QueueNext(std::unique_ptr<IAudioDecoder> Next, std::optional<float> LoudnessDb = std::nullopt);

        /**
         * @brief Drops the queued next track if its transition hasn't started.
         * @return True if nothing is queued any more; false if the transition already started
         *         (it completes, and TrackChanged follows).
         */
        bool CancelNext();

        /** @brief True if a next track is queued (started or not). */
        bool HasQueuedNext() const;

        /** @brief 0 = gapless (default). Up to 12 s (plan 4.5). Equal-power curves, at most half of either track. */
        void SetCrossfade(std::chrono::milliseconds Length);
        std::chrono::milliseconds GetCrossfade() const { return std::chrono::milliseconds{CrossfadeMs.load()}; }

        /**
         * @brief Where the previous track's clock stood when the queued one became audible (the
         *        start of a fade, or the gapless boundary): the media time the previous track played.
         */
        std::chrono::milliseconds GetHandOverPosition() const { return std::chrono::milliseconds{HandOverPositionMs.load()}; }

        /** @brief Called (on the decode thread) when the queued track becomes audible. Keep it fast. */
        void SetTrackChangedCallback(std::function<void()> Callback);
        /** @brief Starts or resumes output. */
        void Play();
        /** @brief Pauses output; the decode buffer stays filled. */
        void Pause();
        /** @brief Jumps to Position; buffered audio is discarded. */
        void Seek(std::chrono::milliseconds Position);
        /** @brief Stops and unloads. */
        void Stop();

        /**
         * @brief Playback rate for drift correction (The Jam, doc §10.2: ±2%). Clamped to [0.5, 2.0].
         * Applied in the audio callback, so it takes effect within one device period.
         * Pitch follows the rate, which is inaudible at ±2%.
         */
        void SetPlaybackRate(double Rate);
        double GetPlaybackRate() const { return PlaybackRate.load(); }

        /**
         * @brief Loudness normalisation from the track's `loudnessDb` (YTM's "stable volume").
         * Positive values (louder than reference) are attenuated to match; quiet tracks are
         * boosted at most +6 dB, and the output limiter (PeakLimiter, -0.1 dBFS) keeps a boosted
         * peak from clipping. Pass 0 to disable for this track.
         */
        void SetTrackLoudnessDb(float LoudnessDb);

        /** @brief 0..1 linear slider value; a perceptual (cubic) curve is applied. */
        void SetVolume(float Linear);
        float GetVolume() const { return Volume.load(); }

        PlayerState GetState() const { return State.load(); }
        /** @brief Sample-accurate playback position. */
        std::chrono::milliseconds GetPosition() const;
        std::chrono::milliseconds GetDuration() const { return std::chrono::milliseconds{DurationMs.load()}; }
        /** @brief Callback-thread underruns since Load (diagnostics; should stay 0). */
        std::uint64_t GetUnderrunCount() const { return Underruns.load(); }
        /** @brief True if the open device runs in WASAPI exclusive mode. */
        bool IsExclusive() const { return bExclusiveActive.load(); }

        /** @brief Called on every state change, from whichever thread caused it. Keep it fast. */
        void SetStateCallback(StateCallback Callback);

        /**
         * @brief Switches the output device (plan 7.1.4). Empty = the system default, which
         *        follows Windows default-device changes.
         *
         * While a track is open the device is reopened at once with the same format; the ring
         * buffer, decoder and position clock are untouched, so playback continues where it was.
         * Otherwise it applies from the next Load.
         * @param DeviceId An Id from ListOutputDevices(), or empty.
         * @note Call from the thread that calls Load/Stop (the playback worker).
         */
        void SetOutputDevice(const std::string& DeviceId);
        /** @brief The preferred device (empty = system default). */
        const std::string& GetOutputDevice() const { return Options.DeviceId; }

        /**
         * @brief The visualizer tap (v12): post-mix, pre-volume mono copy of what the device gets.
         *        Off until someone enables it (AudioTap::SetEnabled); then the callback copies into it.
         */
        AudioTap& GetAudioTap() { return Tap; }
        const AudioTap& GetAudioTap() const { return Tap; }

        /** @brief miniaudio data callback trampoline target. Public only for the C callback; not API. */
        void RenderAudio(float* Out, std::uint32_t FrameCount);

    private:
        void DecodeLoop(std::stop_token Token);
        /** Decode thread: writes Samples into the ring, waiting while full. False if interrupted by stop/seek. */
        bool WriteAll(const std::stop_token& Token, const float* Samples, std::size_t Count);
        void SetState(PlayerState NewState);
        /** Asks Options.OutputGate (true without one); logs a refusal. */
        bool OutputAllowed() const;
        void StartDevice(const PcmFormat& Format);
        void StopDevice();
        /** Callback (or Load with no device running): the single writer of the position clock. */
        void PublishPosition(long long BaseMs, std::uint64_t Frames);

        PlayerOptions Options;

        // --- Shared with the audio callback (atomics only) ---
        std::atomic<PlayerState> State{PlayerState::Idle};
        std::atomic<bool> bOutputRunning{false};
        std::atomic<float> Volume{1.0f};
        std::atomic<float> Gain{1.0f};
        std::atomic<float> NormalisationGain{1.0f};
        std::atomic<double> PlaybackRate{1.0};
        /** Callback-thread only (created in Load before the device starts). */
        std::unique_ptr<VariableRateResampler> Resampler;
        std::uint64_t SeenFlushes = 0;
        /**
         * The position clock: BasePositionMs + FramesSinceBase. Written only by the callback (and by
         * Load while no device runs) through PublishPosition, a seqlock, so GetPosition never pairs
         * one update's base with another's frame count.
         */
        std::atomic<std::uint32_t> PositionSeq{0};
        std::atomic<std::uint64_t> FramesSinceBase{0};
        std::atomic<long long> BasePositionMs{0};
        /** The target of the seek being flushed: set by the decode thread before RequestFlush, applied by the callback with the flush. */
        std::atomic<long long> PendingSeekBaseMs{0};
        std::atomic<long long> DurationMs{0};
        std::atomic<std::uint64_t> Underruns{0};
        std::atomic<bool> bDecodeFinished{false};
        std::atomic<std::uint32_t> Channels{2};
        std::atomic<std::uint32_t> SampleRate{44100};
        /** Visualizer tap: the callback is its only producer (lock-free, overwriting). */
        AudioTap Tap;
        /** Output limiter after volume and loudness gain. Callback-only (prepared in Load before the device starts). */
        PeakLimiter Limiter;

        // --- Track transitions (gapless / crossfade) ---
        /** Ring frame index (since last flush) where the next track starts; UINT64_MAX = none. Written by decode thread, read by callback. */
        std::atomic<std::uint64_t> PendingBoundary{UINT64_MAX};
        /** Set by the callback when it crosses PendingBoundary; consumed by the decode thread. */
        std::atomic<bool> bTrackChanged{false};
        /** Callback-only: source frames consumed since the last flush. */
        std::uint64_t ConsumedSinceFlush = 0;
        std::atomic<long long> CrossfadeMs{0};
        /** Loudness gain of the queued track, applied by the callback at the boundary; NaN = keep the current one. */
        std::atomic<float> PendingNormalisationGain{std::numeric_limits<float>::quiet_NaN()};
        /** The previous track's clock at the last boundary (written by the callback). */
        std::atomic<long long> HandOverPositionMs{0};
        std::function<void()> OnTrackChanged;

        // --- Decode thread control ---
        mutable std::mutex ControlMutex;
        std::condition_variable_any ControlCv;
        std::unique_ptr<IAudioDecoder> Decoder;
        /** Queued next track (not yet started). */
        std::unique_ptr<IAudioDecoder> NextDecoder;
        /** Track whose audio is still audible after the decode thread moved on (kept for seeks before the boundary). */
        std::unique_ptr<IAudioDecoder> PreviousDecoder;
        /**
         * The decode thread has started mixing NextDecoder in (a fade is under way): it uses the
         * decoder outside the lock, so QueueNext/CancelNext must leave it alone. Guarded by ControlMutex.
         */
        bool bNextCommitted = false;
        /** The decode thread declared Ended: a late QueueNext is refused (the controller loads the next track itself). Guarded by ControlMutex. */
        bool bEndCommitted = false;
        long long PendingSeekMs = -1;
        /** Whether the current device actually opened exclusive (it can fall back to shared). */
        std::atomic<bool> bExclusiveActive{false};
        std::unique_ptr<SpscRing> Ring;
        std::jthread DecodeThread;

        StateCallback OnState;
        std::mutex CallbackMutex;

        /** Opaque miniaudio device (ma_device*). */
        void* Device = nullptr;
    };
} // namespace unsignedhx
