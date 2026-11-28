#include "engine/Public/Migration/MatchCache.h"

#include <fstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    constexpr std::uintmax_t MaxFileBytes = 64ull * 1024 * 1024;
    constexpr std::size_t MaxEntries = 200'000;

    bool IsValidKey(const std::string& Key) { return !Key.empty() && Key.size() <= 40 && (Key.starts_with("sp:") || Key.starts_with("x:")); }
} // namespace

MatchCache::MatchCache(std::filesystem::path InFile) : File(std::move(InFile)) {}

void MatchCache::Load() {
    Forward.clear();
    Reverse.clear();
    bDirty = false;
    std::error_code Ec;
    const std::uintmax_t Size = std::filesystem::file_size(File, Ec);
    if (Ec || Size == 0 || Size > MaxFileBytes) {
        return;
    }
    std::ifstream In(File, std::ios::binary);
    const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxFileBytes});
    if (!Doc || !Doc->is_object()) {
        YTM_LOG(LogMigration, Warning, "matches.json is unreadable; starting with an empty match cache");
        return;
    }
    if (const auto It = Doc->find("forward"); It != Doc->end() && It->is_object()) {
        for (const auto& [Key, Value] : It->items()) {
            if (IsValidKey(Key) && Forward.size() < MaxEntries) {
                Forward[Key] = MatchOutcomeFromJson(Value);
            }
        }
    }
    if (const auto It = Doc->find("reverse"); It != Doc->end() && It->is_object()) {
        for (const auto& [Key, Value] : It->items()) {
            if (IsValidVideoId(Key) && Value.is_string() && (Value.get<std::string>().empty() || IsValidSpotifyId(Value.get<std::string>())) &&
                Reverse.size() < MaxEntries) {
                Reverse[Key] = Value.get<std::string>();
            }
        }
    }
}

Result<void> MatchCache::Save() {
    if (!bDirty) {
        return {};
    }
    nlohmann::json Doc = {{"version", 1}, {"forward", nlohmann::json::object()}, {"reverse", nlohmann::json::object()}};
    for (const auto& [Key, Value] : Forward) {
        Doc["forward"][Key] = ToJson(Value);
    }
    for (const auto& [Key, Value] : Reverse) {
        Doc["reverse"][Key] = Value;
    }
    const std::string Text = Doc.dump();
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    Result<void> Written = WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    if (Written) {
        bDirty = false;
    }
    return Written;
}

std::optional<MatchOutcome> MatchCache::Get(const std::string& Key) const {
    const auto It = Forward.find(Key);
    return It == Forward.end() ? std::nullopt : std::optional<MatchOutcome>(It->second);
}

const MatchOutcome* MatchCache::Find(const std::string& Key) const {
    const auto It = Forward.find(Key);
    return It == Forward.end() ? nullptr : &It->second;
}

void MatchCache::Put(const std::string& Key, const MatchOutcome& Outcome) {
    if (!IsValidKey(Key)) {
        return;
    }
    if (const auto It = Forward.find(Key); It != Forward.end() && (It->second.bUserChosen || It->second.bSkipped)) {
        return; // the user's decision stands
    }
    Forward[Key] = Outcome;
    bDirty = true;
}

void MatchCache::PutUserChoice(const std::string& Key, const std::string& VideoId, const bool bSkip) {
    if (!IsValidKey(Key) || (!bSkip && !IsValidVideoId(VideoId))) {
        return;
    }
    MatchOutcome& M = Forward[Key];
    M.bSkipped = bSkip;
    M.bUserChosen = !bSkip;
    M.VideoId = bSkip ? std::string() : VideoId;
    if (!bSkip) {
        M.Confidence = MatchConfidence::Matched;
    }
    bDirty = true;
}

std::optional<std::string> MatchCache::GetSpotifyFor(const std::string& VideoId) const {
    const auto It = Reverse.find(VideoId);
    return It == Reverse.end() ? std::nullopt : std::optional<std::string>(It->second);
}

void MatchCache::PutSpotifyFor(const std::string& VideoId, const std::string& SpotifyId) {
    if (!IsValidVideoId(VideoId) || (!SpotifyId.empty() && !IsValidSpotifyId(SpotifyId))) {
        return;
    }
    Reverse[VideoId] = SpotifyId;
    bDirty = true;
}

void MatchCache::Clear() {
    Forward.clear();
    Reverse.clear();
    bDirty = false;
    std::error_code Ec;
    std::filesystem::remove(File, Ec);
}

} // namespace unsignedhx
