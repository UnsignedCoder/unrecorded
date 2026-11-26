#pragma once

#include <QObject>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <thread>

namespace unsignedhx {

    /**
     * @brief Finds UI freezes: logs the GUI thread's call stack whenever it stops processing
     *        events for longer than a threshold.
     *
     * A QTimer on the GUI thread bumps a heartbeat every 50 ms; a watcher thread checks it. When
     * the heartbeat is older than StallThreshold, the watcher samples the GUI thread's stack
     * (CrashReporter::CaptureThreadStack) every SampleInterval, up to MaxSamples, and when the
     * thread recovers logs one Warning with how long it was stuck and where, plus the later
     * samples at Info level (a long stall usually moves through several places). A stall that
     * passes HangThreshold is also logged (Error) while it lasts, since a hang never recovers.
     * This is how "the app is laggy" becomes a file and a line (user report 2026-11-26), and it
     * enforces CONTRIBUTING rule 10 in the field.
     *
     * @note Cheap: one timer tick per 50 ms and a thread that sleeps; stack capture only during
     *       a stall.
     * @see docs/PERFORMANCE.md
     */
    class UiStallWatchdog final : public QObject {
        Q_OBJECT
    public:
        /** @brief Starts watching the thread this object is created on (the GUI thread). */
        explicit UiStallWatchdog(std::chrono::milliseconds InStallThreshold = std::chrono::milliseconds{250}, QObject* Parent = nullptr);
        /** @brief Stops the watcher thread. */
        ~UiStallWatchdog() override;

        /** @brief Number of stalls logged so far (tests). */
        int GetStallCount() const { return StallCount.load(); }

    private:
        /** Watcher thread body. */
        void Watch(std::stop_token Token);

        /** Time between stack samples while a stall lasts. */
        static constexpr std::chrono::milliseconds SampleInterval{250};
        /** Samples kept per stall (the first is logged as a Warning, the rest as Info). */
        static constexpr std::size_t MaxSamples = 8;
        /** A stall this long is logged while it lasts (a hang never "recovers", so it would never be logged). */
        static constexpr std::chrono::milliseconds HangThreshold{5000};

        /** Ticks on the GUI thread; each tick refreshes Heartbeat. */
        QTimer Ticker;
        /** Last GUI-thread tick, steady_clock ticks. */
        std::atomic<long long> Heartbeat{0};
        /** How long the GUI thread may be busy before it counts as a stall. */
        std::chrono::milliseconds StallThreshold;
        /** Win32 id of the GUI thread. */
        unsigned long GuiThreadId = 0;
        /** Stalls logged. */
        std::atomic<int> StallCount{0};
        /** The watcher. */
        std::jthread Watcher;
    };

} // namespace unsignedhx
