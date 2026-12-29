#pragma once
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <memory>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {
    /**
     * @brief The next track, opened ahead of time for a gapless or crossfaded transition (ADR-0247).
     *
     * Backend-specific: only the backend that prepared it can queue it. Dropping it closes it.
     */
    class IPlaybackBackend;
    struct PreparedTrack {
        virtual ~PreparedTrack() = default;
        /** The backend that prepared it (the only one that can queue it). */
        const IPlaybackBackend* Owner = nullptr;
        /** The track it plays. */
        std::string VideoId;
        /** Opened from the encrypted cache (the play shows source "cache"). */
        bool bFromCache = false;
        /** Stats URLs for reporting the play: a streamed track's own; for a cached one the controller fetches them. */
        std::optional<PlaybackTracking> Tracking;
    };

    /**
     * @brief One way of playing a track: the native engine, or the WebView2 fallback.
     *
     * The playback controller (queue, UI, Jam) talks only to this interface, so a switch to
     * the fallback after a failed canary or a NeedsFallback resolve is invisible to it.
     *
     * Semantics follow Player: Load prepares a track without starting it, Play starts or
     * resumes, Ended is reported once per track.
     *
     * @see NativeBackend, FallbackBackend, docs/engine/FALLBACK_PLAYER.md
     */
    class IPlaybackBackend {
    public:
        /** Called on a backend thread whenever the state changes. Keep it short. */
        using StateCallback = std::function<void(PlayerState)>;

        virtual ~IPlaybackBackend() = default;

        /** @brief Short name for logs and the UI badge ("native", "fallback"). */
        virtual const char* GetName() const = 0;
        /**
         * @brief Prepares VideoId for playback (the previous track stops).
         * @note May block (the native backend resolves the stream); call from a worker thread.
         */
        virtual Result<void> Load(const std::string& VideoId) = 0;
        /** @brief Starts or resumes playback. */
        virtual void Play() = 0;
        /** @brief Pauses playback. */
        virtual void Pause() = 0;
        /** @brief Seeks within the current track. */
        virtual void Seek(std::chrono::milliseconds Position) = 0;
        /** @brief Stops and unloads the current track. */
        virtual void Stop() = 0;
        /** @brief Volume, 0..1 (the backend applies its own curve). */
        virtual void SetVolume(float Linear) = 0;

        /** @brief Current state. */
        virtual PlayerState GetState() const = 0;
        /** @brief Playback position of the current track. */
        virtual std::chrono::milliseconds GetPosition() const = 0;
        /** @brief Length of the current track (0 if unknown yet). */
        virtual std::chrono::milliseconds GetDuration() const = 0;
        /** @brief Whether SetPlaybackRate-style drift correction is possible (Jam, 10.6.7). */
        virtual bool SupportsRateControl() const = 0;
        /** @brief Registers the state-change callback (replaces any previous one). */
        virtual void SetStateCallback(StateCallback Callback) = 0;

        /**
         * @brief Plays a track from a local byte source (the encrypted audio cache, 5.6.6).
         * @param LoudnessDb The loudness stored with the cached copy, for normalisation (none: unknown).
         * @return InvalidState for backends that can't (the fallback plays only YouTube's own stream).
         */
        virtual Result<void> LoadSource(std::shared_ptr<IByteSource> Source, std::optional<double> LoudnessDb) {
            (void)Source;
            (void)LoudnessDb;
            return MakeError(ErrorCode::InvalidState, "this backend cannot play local sources");
        }
        /** @brief Stats URLs of the current track if this backend must report plays itself (4.9), else nullptr. */
        virtual const PlaybackTracking* GetTracking() const { return nullptr; }
        /** @brief True while an ad plays (only YouTube's own player shows ads). */
        virtual bool IsPlayingAd() const { return false; }
        /**
         * @brief Downloaded parts of the current track as fractions of its length, [start, end)
         *        in 0..1, merged and sorted (seek bar buffered indicator, 7.1.3). Empty = unknown.
         */
        virtual std::vector<std::pair<double, double>> GetBufferedRanges() const { return {}; }
        /** @brief Playback rate for Jam drift correction, where SupportsRateControl() (native). Others ignore it. v8. */
        virtual void SetPlaybackRate(double Rate) { (void)Rate; }
        /** @brief Output device for backends that own one (native); empty = system default. Others ignore it. */
        virtual void SetOutputDevice(const std::string& DeviceId) { (void)DeviceId; }

        // --- Gapless / crossfade (ADR-0247). Only the native backend can; the defaults say no. ---

        /** @brief True if this backend can start a queued next track gaplessly or crossfaded. */
        virtual bool SupportsTransitions() const { return false; }
        /**
         * @brief Resolves and opens VideoId as the next track, without touching the current one.
         * @note May block (resolves the stream). Safe on any thread, concurrently with playback.
         */
        virtual Result<std::unique_ptr<PreparedTrack>> PrepareNext(const std::string& VideoId) {
            (void)VideoId;
            return MakeError(ErrorCode::InvalidState, "this backend has no gapless transitions");
        }
        /** @brief As PrepareNext, from a local byte source (the encrypted cache). Any thread. */
        virtual Result<std::unique_ptr<PreparedTrack>> PrepareNextSource(const std::string& VideoId, std::shared_ptr<IByteSource> Source,
                                                                         std::optional<double> LoudnessDb) {
            (void)VideoId;
            (void)Source;
            (void)LoudnessDb;
            return MakeError(ErrorCode::InvalidState, "this backend has no gapless transitions");
        }
        /**
         * @brief Queues a prepared track to follow the current one: it starts gaplessly when the
         *        current one ends, or crossfaded (the length the backend was given) before that.
         *        Replaces a queued track whose transition hasn't started. The track-changed
         *        callback fires when it becomes audible.
         * @return An error if it can't (another backend's track, format mismatch, the transition
         *         or the end already under way): the current track then ends normally.
         */
        virtual Result<void> QueueNext(std::unique_ptr<PreparedTrack> Next) {
            (void)Next;
            return MakeError(ErrorCode::InvalidState, "this backend has no gapless transitions");
        }
        /** @brief Drops the queued next track. @return False if its transition already started (it will complete). */
        virtual bool CancelNext() { return true; }
        /** @brief After the track-changed callback: the queued track's details (tracking, buffered ranges) become the current track's. */
        virtual void AdoptNext() {}
        /** @brief Where the previous track's clock stood when the queued one became audible. */
        virtual std::chrono::milliseconds GetHandOverPosition() const { return std::chrono::milliseconds{0}; }
        /** @brief Called on a backend thread when a queued track becomes audible. Keep it short. */
        virtual void SetTrackChangedCallback(std::function<void()> Callback) { (void)Callback; }
    };
} // namespace unsignedhx
