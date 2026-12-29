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
     * Two modes:
     * - **Polling** (desktop): QueryOnline on its own thread and calls back on changes. On
     *   Windows that is the Network List Manager (`INetworkListManager::GetConnectivity`,
     *   Internet connectivity); on POSIX it is a stub that reports online until a later
     *   platform file says otherwise. ReportNetworkFailure triggers a re-check at once
     *   instead of waiting for the next poll.
     * - **Host-driven** (Android, ADR-0251): no thread; the platform's network callback
     *   (`IAndroidHost::SetNetworkListener`) reports changes through SetOnline.
     *
     * Offline behaviour built on this: library from metadata.json, playback from the
     * encrypted cache, uncached tracks greyed out in the UI.
     */
    class NetworkMonitor {
    public:
        using ChangeCallback = std::function<void(bool bOnline)>;

        /** @brief Tag for the host-driven constructor. */
        struct HostDriven {
            explicit HostDriven() = default;
        };

        /** @brief Polling mode. */
        explicit NetworkMonitor(std::chrono::milliseconds PollInterval = std::chrono::seconds(10));
        /** @brief Host-driven mode: starts at bInitiallyOnline, changes only through SetOnline. */
        NetworkMonitor(HostDriven, bool bInitiallyOnline);
        ~NetworkMonitor();

        NetworkMonitor(const NetworkMonitor&) = delete;
        NetworkMonitor& operator=(const NetworkMonitor&) = delete;

        bool IsOnline() const { return bOnline.load(); }
        bool IsHostDriven() const { return bHostDriven; }
        void SetChangeCallback(ChangeCallback Callback);
        /** @brief A request failed with NetworkUnavailable: re-check now (polling mode; the host's callback is authoritative otherwise). */
        void ReportNetworkFailure();
        /** @brief A new state from the platform (host-driven mode). Calls the change callback if it differs. */
        void SetOnline(bool bNow);
        /** @brief One synchronous connectivity probe (also used by the poll loop). Platform file. */
        static bool QueryOnline();

    private:
        void Update(bool bNow);
        std::atomic<bool> bOnline{true};
        std::atomic<bool> bForceCheck{false};
        bool bHostDriven = false;
        std::mutex CallbackMutex;
        ChangeCallback OnChange;
        std::chrono::milliseconds Interval{0};
        std::jthread Poller;
    };
} // namespace unsignedhx
