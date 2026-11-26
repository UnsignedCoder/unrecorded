#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>

namespace unsignedhx {
    /**
     * @brief Online/offline detection for offline mode (plan 5.7).
     *
     * Polls Windows' Network List Manager (`INetworkListManager::GetConnectivity`, Internet
     * connectivity) on its own thread and calls back on changes. The engine can also report
     * transport failures (ReportNetworkFailure) to flip offline immediately instead of
     * waiting for the next poll.
     *
     * Offline behaviour built on this: library from metadata.json, playback from the
     * encrypted cache, uncached tracks greyed out in the UI.
     */
    class NetworkMonitor {
    public:
        using ChangeCallback = std::function<void(bool bOnline)>;

        explicit NetworkMonitor(std::chrono::milliseconds PollInterval = std::chrono::seconds(10));
        ~NetworkMonitor();

        bool IsOnline() const { return bOnline.load(); }
        void SetChangeCallback(ChangeCallback Callback);
        /** @brief A request failed with NetworkUnavailable: re-check now. */
        void ReportNetworkFailure();
        /** @brief One synchronous connectivity probe (also used by the poll loop). */
        static bool QueryOnline();

    private:
        void Update(bool bNow);
        std::atomic<bool> bOnline{true};
        std::atomic<bool> bForceCheck{false};
        std::mutex CallbackMutex;
        ChangeCallback OnChange;
        std::chrono::milliseconds Interval;
        std::jthread Poller;
    };
} // namespace unsignedhx
