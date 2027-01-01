#include "engine/Public/Net/NetworkPolicy.h"

// The network policy table (Engine API v22, ADR-0342). Pure, so the whole table is a unit test
// (tests/engine/Net/NetworkPolicyTests.cpp); the engine re-decides on every NetworkMonitor
// conditions change and every SetNetworkPolicy.

namespace unsignedhx {

NetworkPolicyDecision DecideNetworkPolicy(const NetworkPolicySettings& Settings, const NetworkConditions& Conditions) {
    NetworkPolicyDecision Decision;
    Decision.Kind = Conditions.Kind;
    Decision.bDataSaver = Conditions.bDataSaver;
    Decision.DownloadQuality = Settings.DownloadQuality.value_or(AudioQuality::Auto);
    switch (Conditions.Kind) {
    case NetworkKind::Offline:
        Decision.StreamQuality = Settings.UnmeteredQuality;
        Decision.bPrefetch = false;
        Decision.bDownloads = false;
        break;
    case NetworkKind::Unmetered:
        Decision.StreamQuality = Settings.UnmeteredQuality;
        Decision.bPrefetch = true;
        Decision.bDownloads = true;
        break;
    case NetworkKind::Metered:
        Decision.StreamQuality = Settings.MeteredQuality;
        if (Conditions.bDataSaver && Decision.StreamQuality == AudioQuality::Auto) {
            // "Quality caps at Normal unless the user overrode it" (MOBILE_UX.md): Auto is no
            // override, an explicit High is.
            Decision.StreamQuality = AudioQuality::Normal;
        }
        Decision.bPrefetch = Settings.bMeteredPrefetch && !Conditions.bDataSaver;
        Decision.bDownloads = !Settings.bDownloadsUnmeteredOnly;
        Decision.bBackgroundSync = !Conditions.bDataSaver;
        break;
    }
    return Decision;
}

const char* ToString(const AudioQuality Quality) {
    switch (Quality) {
    case AudioQuality::Auto:
        return "auto";
    case AudioQuality::Normal:
        return "normal";
    case AudioQuality::Low:
        return "low";
    case AudioQuality::High:
        return "high";
    }
    return "auto";
}

const char* ToString(const NetworkKind Kind) {
    switch (Kind) {
    case NetworkKind::Offline:
        return "offline";
    case NetworkKind::Unmetered:
        return "unmetered";
    case NetworkKind::Metered:
        return "metered";
    }
    return "unmetered";
}

} // namespace unsignedhx
