#pragma once
#include <optional>

#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {
    /**
     * @brief What the user chose per network kind (Engine API v22, ADR-0342). The defaults are
     *        MOBILE_UX.md "Network and Data Saver": Wi-Fi streams at Auto and prefetches, mobile
     *        data streams at Normal, doesn't prefetch and doesn't download.
     *
     * The desktop's polling monitor always reports Unmetered, so only UnmeteredQuality and
     * DownloadQuality matter there and the desktop keeps its pre-v22 behaviour.
     */
    struct NetworkPolicySettings {
        /** Streaming quality on Wi-Fi / Ethernet (the app's `playback.quality`). */
        AudioQuality UnmeteredQuality = AudioQuality::Auto;
        /** Streaming quality on mobile data (`network.mobile_quality`). */
        AudioQuality MeteredQuality = AudioQuality::Normal;
        /** Prefetch the next tracks on mobile data too (`network.mobile_prefetch`). */
        bool bMeteredPrefetch = false;
        /** Downloads wait for Wi-Fi (`downloads.wifi_only`). */
        bool bDownloadsUnmeteredOnly = true;
        /** Quality of offline downloads (`downloads.quality`); nullopt = Auto, the desktop's pre-v22 behaviour. */
        std::optional<AudioQuality> DownloadQuality;

        bool operator==(const NetworkPolicySettings&) const = default;
    };

    /** @brief The network as the policy sees it. */
    struct NetworkConditions {
        NetworkKind Kind = NetworkKind::Unmetered;
        /** Android Data Saver restricts this app. */
        bool bDataSaver = false;

        bool operator==(const NetworkConditions&) const = default;
    };

    /** @brief What the engine does on the current network (Events::NetworkPolicyChanged). */
    struct NetworkPolicyDecision {
        NetworkKind Kind = NetworkKind::Unmetered;
        bool bDataSaver = false;
        /** Quality for new streams (playback and prefetch). Tracks already playing keep theirs. */
        AudioQuality StreamQuality = AudioQuality::Auto;
        /** The controller may prefetch the next tracks into the cache. */
        bool bPrefetch = true;
        /** The offline downloader may run; otherwise its queue waits (DownloadProgress::bWaitingForNetwork). */
        bool bDownloads = true;
        /**
         * v24: the library may sync on its own (periodic, on focus, at startup). Off on mobile data
         * with Data Saver. What the user asks for (Sync now, sign-in) and edits still go through.
         */
        bool bBackgroundSync = true;
        /** Quality for offline downloads. */
        AudioQuality DownloadQuality = AudioQuality::Auto;

        bool operator==(const NetworkPolicyDecision&) const = default;
    };

    /**
     * @brief The policy table (ADR-0342):
     * - Unmetered: UnmeteredQuality, prefetch, downloads. Data Saver doesn't apply to Wi-Fi.
     * - Metered: MeteredQuality (Data Saver caps Auto at Normal; an explicit High or Low stays),
     *   prefetch only if bMeteredPrefetch and no Data Saver, downloads only if not bDownloadsUnmeteredOnly,
     *   no background library sync under Data Saver (v24).
     * - Offline: UnmeteredQuality (nothing streams anyway), no prefetch, no downloads.
     */
    NetworkPolicyDecision DecideNetworkPolicy(const NetworkPolicySettings& Settings, const NetworkConditions& Conditions);

    /** @brief "auto", "normal", "low" or "high", for logs. */
    const char* ToString(AudioQuality Quality);
    /** @brief "offline", "unmetered" or "metered", for logs. */
    const char* ToString(NetworkKind Kind);
} // namespace unsignedhx
