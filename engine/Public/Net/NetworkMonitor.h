#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace unsignedhx {
    /**
     * @brief What kind of network the default route is, for the quality and download policy
     *        (ADR-0263, ADR-0291). The desktop poller knows only online/offline and reports
     *        Unmetered when online.
     */
    enum class NetworkKind : std::uint8_t {
        /** No default network with internet. */
        Offline,
        /** Wi-Fi or Ethernet (`NET_CAPABILITY_NOT_METERED`). */
        Unmetered,
        /** Mobile data or a hotspot marked metered. */
        Metered,
    };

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
        /** @brief Called after any change of online, kind or Data Saver (v22, the network policy, ADR-0342). */
        using ConditionsCallback = std::function<void()>;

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
        /** @brief Called (after the change callback) whenever online, the kind or Data Saver changes. */
        void SetConditionsCallback(ConditionsCallback Callback);
        /** @brief A request failed with NetworkUnavailable: re-check now (polling mode; the host's callback is authoritative otherwise). */
        void ReportNetworkFailure();
        /** @brief A new state from the platform (host-driven mode). Calls the change callback if it differs. */
        void SetOnline(bool bNow);
        /**
         * @brief The platform's full view of the default network (host-driven mode, Android's
         *        `registerDefaultNetworkCallback` and Data Saver): updates the kind and Data Saver,
         *        then SetOnline(bNowOnline).
         */
        void SetHostState(bool bNowOnline, bool bUnmetered, bool bDataSaver);
        /** @brief Offline, Unmetered or Metered. Polling mode: Unmetered whenever online. */
        NetworkKind GetKind() const;
        /** @brief Android Data Saver is on for this app (background data restricted); always false on the desktop. */
        bool IsDataSaver() const { return bDataSaver.load(); }
        /** @brief One synchronous connectivity probe (also used by the poll loop). Platform file. */
        static bool QueryOnline();

    private:
        /** @return true if the online state flipped (the change callback has run). */
        bool Update(bool bNow);
        void NotifyConditions();
        std::atomic<bool> bOnline{true};
        std::atomic<bool> bForceCheck{false};
        /** Host-driven: the default network is not metered. Polling mode keeps true. */
        std::atomic<bool> bUnmetered{true};
        /** Host-driven: Data Saver restricts this app. */
        std::atomic<bool> bDataSaver{false};
        bool bHostDriven = false;
        std::mutex CallbackMutex;
        ChangeCallback OnChange;
        ConditionsCallback OnConditions;
        std::chrono::milliseconds Interval{0};
        std::jthread Poller;
    };
} // namespace unsignedhx
