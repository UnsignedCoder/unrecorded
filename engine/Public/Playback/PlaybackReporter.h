#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {
    /** @brief Pure helpers for YouTube's playback-stats pings (unit-tested offline). */
    namespace PlaybackPings {
        /** @brief A 16-character client playback nonce (one per play), from a CSPRNG; CryptoError if the RNG fails. */
        Result<std::string> MakeCpn();
        /** @brief "Playback started" ping: base + `ver=2&cpn=..&cmt=0&el=detailpage`. */
        std::string BuildPlaybackPing(const std::string& BaseUrl, const std::string& Cpn);
        /**
         * @brief Watch-time ping for one watched segment: `st`/`et` (segment, seconds), `cmt`
         *        (current time), `len`, `state` (playing/paused) plus ver/cpn/el.
         */
        std::string BuildWatchtimePing(const std::string& BaseUrl, const std::string& Cpn, double StartSeconds, double EndSeconds, double LengthSeconds,
                                       bool bPlaying);
    } // namespace PlaybackPings

    /**
     * @brief Tells YouTube what the user played (plan 4.9), so history and recommendations
     *        keep learning as they do on the website.
     *
     * Per play: one playback ping at Begin, then watch-time pings for the segments actually
     * listened to. A segment is flushed after 10 s, then every 40 s, and on pause, seek and End.
     * Seeks start a new segment, so skipped audio is never reported as watched.
     *
     * Pings are sent on an owned worker thread, so the caller (playback controller or CLI
     * loop) never blocks on the network. The send function is normally
     * InnerTubeClient::SendStatsPing, which validates the URL, rate-limits, and sends nothing
     * when signed out.
     *
     * @note Native backend only. YouTube's own player reports for itself on the fallback.
     * @see InnerTubeClient::SendStatsPing, docs/engine/AUDIO_PIPELINE.md
     */
    class PlaybackReporter {
    public:
        /** Sends one fully built ping URL. */
        using SendFn = std::function<Result<void>(const std::string& Url)>;

        explicit PlaybackReporter(SendFn InSend);
        ~PlaybackReporter();

        PlaybackReporter(const PlaybackReporter&) = delete;
        PlaybackReporter& operator=(const PlaybackReporter&) = delete;

        /** @brief A new play started (sends the playback ping). Ends any previous play first. */
        void Begin(const PlaybackTracking& Tracking, std::chrono::seconds Length);
        /**
         * @brief Feeds the playback clock (call about once a second).
         * @param Position Current position.
         * @param bPlaying Whether audio is actually playing (not paused or buffering).
         */
        void Update(std::chrono::milliseconds Position, bool bPlaying);
        /** @brief The play ended or was skipped: flushes the last segment. */
        void End();

        /** @brief Pings successfully sent so far (tests and diagnostics). */
        int GetSentCount() const;
        /** @brief Blocks until every queued ping was attempted (tests). */
        void Flush();

    private:
        /** Queues a watch-time ping for [SegmentStart, LastPosition] if it is non-empty. Caller holds Mutex. */
        void FlushSegmentLocked(bool bPlayingState);
        void Enqueue(std::string Url);
        void Worker(std::stop_token Token);

        SendFn Send;
        // --- Current play (guarded by Mutex) ---
        PlaybackTracking Current;
        std::string Cpn;
        double LengthSeconds = 0.0;
        bool bActive = false;
        bool bWasPlaying = false;
        std::chrono::milliseconds SegmentStart{0};
        std::chrono::milliseconds LastPosition{0};
        /** Watch-time pings sent for this play (first flush after 10 s, then every 40 s). */
        int SegmentsSent = 0;
        // --- Send queue ---
        std::deque<std::string> Queue;
        int InFlight = 0;
        int Sent = 0;
        mutable std::mutex Mutex;
        std::condition_variable_any Cv;
        std::condition_variable_any DrainedCv;
        std::jthread Thread;
    };
} // namespace unsignedhx
