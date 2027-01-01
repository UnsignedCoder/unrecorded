#pragma once
// The user's network policy (Wi-Fi only downloads, qualities) as EngineHost last saw it, for a
// process that a job or the media service starts with no UI to push the settings (ADR-0355).

#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Paths.h"
#include "engine/Public/Net/NetworkPolicy.h"

namespace unsignedhx::android::NetworkPolicyFile {

inline std::filesystem::path File() { return Paths::GetNoBackupDir() / "network-policy.json"; }

/** Writes the policy if it differs from the file's last content. Errors are ignored: the defaults are the careful ones. */
inline void Save(const NetworkPolicySettings& Policy) {
    static std::mutex Lock;
    static std::optional<NetworkPolicySettings> Written;
    std::lock_guard Guard(Lock);
    if (Written == Policy) return;
    const nlohmann::json Out = {
        {"wifi", static_cast<int>(Policy.UnmeteredQuality)},
        {"mobile", static_cast<int>(Policy.MeteredQuality)},
        {"mobilePrefetch", Policy.bMeteredPrefetch},
        {"wifiOnly", Policy.bDownloadsUnmeteredOnly},
        {"download", Policy.DownloadQuality ? static_cast<int>(*Policy.DownloadQuality) : -1},
    };
    std::filesystem::path Temp = File();
    Temp += ".tmp";
    {
        std::ofstream Stream(Temp, std::ios::trunc);
        Stream << Out.dump();
        if (!Stream) return;
    }
    std::error_code Ec;
    std::filesystem::rename(Temp, File(), Ec);
    if (!Ec) Written = Policy;
}

/** The saved policy, or nullopt (no file, or not one of ours). */
inline std::optional<NetworkPolicySettings> Load() {
    std::ifstream Stream(File());
    const nlohmann::json In = nlohmann::json::parse(Stream, nullptr, false);
    if (!In.is_object()) return std::nullopt;
    const auto Number = [&In](const char* Key) {
        const auto It = In.find(Key);
        return It != In.end() && It->is_number_integer() ? It->get<int>() : -1;
    };
    const auto Quality = [&Number](const char* Key) -> std::optional<AudioQuality> {
        const int Value = Number(Key);
        if (Value < 0 || Value > static_cast<int>(AudioQuality::High)) return std::nullopt;
        return static_cast<AudioQuality>(Value);
    };
    const auto Flag = [&In](const char* Key, const bool bDefault) {
        const auto It = In.find(Key);
        return It != In.end() && It->is_boolean() ? It->get<bool>() : bDefault;
    };
    NetworkPolicySettings Out;
    Out.UnmeteredQuality = Quality("wifi").value_or(Out.UnmeteredQuality);
    Out.MeteredQuality = Quality("mobile").value_or(Out.MeteredQuality);
    Out.bMeteredPrefetch = Flag("mobilePrefetch", Out.bMeteredPrefetch);
    Out.bDownloadsUnmeteredOnly = Flag("wifiOnly", Out.bDownloadsUnmeteredOnly);
    Out.DownloadQuality = Quality("download");
    return Out;
}

} // namespace unsignedhx::android::NetworkPolicyFile
