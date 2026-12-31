#pragma once
#include <atomic>
#include <memory>
#include <mutex>

#include "engine/Public/Playback/PlaybackBackend.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {
    class HttpClient;
    class RangeFetcher;

    /**
     * @brief The native backend: StreamResolver -> RangeFetcher -> Media Foundation -> Player.
     *
     * Load resolves the stream (OpenStream keeps the URL fresh on its own), opens a decoder on
     * it and loads the Player. The track's loudnessDb feeds normalisation (4.6).
     *
     * @note The resolver and HTTP client must outlive this object.
     * @see OpenStream, Player, FallbackBackend
     */
    class NativeBackend final : public IPlaybackBackend {
    public:
        /**
         * @param InResolver videoId -> stream URL.
         * @param InHttp Media range requests.
         * @param InOptions Output options for the Player (device, null output for tests).
         * @param InQuality Audio quality setting.
         */
        NativeBackend(StreamResolver& InResolver, HttpClient& InHttp, PlayerOptions InOptions = {}, AudioQuality InQuality = AudioQuality::Auto);

        const char* GetName() const override { return "native"; }
        Result<void> Load(const std::string& VideoId) override;
        void Play() override { Output.Play(); }
        void Pause() override { Output.Pause(); }
        void Seek(std::chrono::milliseconds Position) override { Output.Seek(Position); }
        void Stop() override;
        void SetVolume(float Linear) override { Output.SetVolume(Linear); }
        PlayerState GetState() const override { return Output.GetState(); }
        std::chrono::milliseconds GetPosition() const override { return Output.GetPosition(); }
        std::chrono::milliseconds GetDuration() const override { return Output.GetDuration(); }
        bool SupportsRateControl() const override { return true; }
        void SetPlaybackRate(double Rate) override { Output.SetPlaybackRate(Rate); }
        void SetStateCallback(StateCallback Callback) override { Output.SetStateCallback(std::move(Callback)); }

        Result<void> LoadSource(std::shared_ptr<IByteSource> Source, std::optional<double> LoudnessDb) override;
        std::vector<std::pair<double, double>> GetBufferedRanges() const override;
        void SetOutputDevice(const std::string& DeviceId) override { Output.SetOutputDevice(DeviceId); }
        const PlaybackTracking* GetTracking() const override { return bTrackingValid ? &CurrentStream.Tracking : nullptr; }

        bool SupportsTransitions() const override { return true; }
        Result<std::unique_ptr<PreparedTrack>> PrepareNext(const std::string& VideoId) override;
        Result<std::unique_ptr<PreparedTrack>> PrepareNextSource(const std::string& VideoId, std::shared_ptr<IByteSource> Source,
                                                                 std::optional<double> LoudnessDb) override;
        Result<void> QueueNext(std::unique_ptr<PreparedTrack> Next) override;
        bool CancelNext() override;
        void AdoptNext() override;
        std::chrono::milliseconds GetHandOverPosition() const override { return Output.GetHandOverPosition(); }
        void SetTrackChangedCallback(std::function<void()> Callback) override { Output.SetTrackChangedCallback(std::move(Callback)); }

        /** @brief The underlying player (gapless queueing, rate control, crossfade). */
        Player& GetPlayer() { return Output; }

        /** @brief Turns loudness normalisation on or off from the next Load (settings, 7.12.2). Thread-safe. */
        void SetNormalization(bool bEnabled) { bNormalize.store(bEnabled); }
        /** @brief The quality for the next Load / PrepareNext (the network policy, v22). Thread-safe. */
        void SetQuality(AudioQuality InQuality) { Quality.store(InQuality); }
        /** @brief The quality new streams resolve at. */
        AudioQuality GetQuality() const { return Quality.load(); }
        /** @brief True if loudness normalisation is on. */
        bool IsNormalizing() const { return bNormalize.load(); }

        /** @brief The loudness Player::SetTrackLoudnessDb gets: the track's when normalising and known, else 0 (no gain). */
        static float TrackGainInputDb(bool bNormalizeOn, std::optional<double> LoudnessDb);

        /** @brief The stream of the last successful Load (tracking URLs for PlaybackReporter). */
        const ResolvedStream& GetCurrentStream() const { return CurrentStream; }

    private:
        /** Stream resolution. */
        StreamResolver& Resolver;
        /** Media requests. */
        HttpClient& Http;
        /** Quality for every Load (set from the policy thread, read on Load). */
        std::atomic<AudioQuality> Quality;
        /** Decode + output. */
        Player Output;
        /** Last loaded stream. */
        ResolvedStream CurrentStream;
        /** False after LoadSource (a cached play has no fresh tracking URLs). */
        bool bTrackingValid = false;
        /** Apply the per-track loudness gain (set from the settings thread, read on Load). */
        std::atomic<bool> bNormalize{true};
        /** The streamed source of the current track (null for cached plays): its fetched ranges are the buffered ranges. */
        std::shared_ptr<RangeFetcher> CurrentSource;
        /** The current track plays from a local source, so all of it is available. */
        bool bFullyBuffered = false;

        /** What the queued next track brings along; it becomes the current track's on AdoptNext. */
        struct QueuedDetails {
            ResolvedStream Stream;
            bool bTrackingValid = false;
            std::shared_ptr<RangeFetcher> Source;
            bool bFullyBuffered = false;
        };
        /** Set by QueueNext, cleared by Load, Stop, CancelNext and AdoptNext (controller worker only). */
        std::optional<QueuedDetails> Queued;
    };
} // namespace unsignedhx
