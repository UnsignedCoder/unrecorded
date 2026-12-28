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
    };
} // namespace unsignedhx
