#include "engine/Public/Lyrics/LyricsOffsetStore.h"

#include <algorithm>
#include <fstream>
#include <system_error>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Lyrics/LyricsCache.h"

namespace unsignedhx::Lyrics {

namespace {
    /** Store key: never the raw id. */
    std::string KeyFor(const std::string& VideoId) {
        return Hash::ToHex(Hash::Sha256("unrecorded.lyrics-offset.v1:" + VideoId));
    }
} // namespace

LyricsOffsetStore::LyricsOffsetStore(std::filesystem::path InFile) : File(std::move(InFile)) {}

std::int64_t LyricsOffsetStore::Normalise(const std::int64_t OffsetMs) {
    const std::int64_t Clamped = std::clamp(OffsetMs, -MaxOffsetMs, MaxOffsetMs);
    const std::int64_t Half = Clamped >= 0 ? StepMs / 2 : -(StepMs / 2);
    return (Clamped + Half) / StepMs * StepMs;
}

void LyricsOffsetStore::EnsureLoaded() {
    if (bLoaded) {
        return;
    }
    bLoaded = true;
    std::error_code Ec;
    const auto Size = std::filesystem::file_size(File, Ec);
    if (Ec || Size > 4 * 1024 * 1024) {
        return;
    }
    std::ifstream In(File, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    Result<nlohmann::json> Parsed = ParseJson(Text, JsonLimits{.MaxDepth = 4, .MaxBytes = 4 * 1024 * 1024});
    if (!Parsed || !Parsed->is_object()) {
        YTM_LOG(LogLyrics, Warning, "lyrics offsets file unreadable; starting empty");
        return;
    }
    const auto Map = Parsed->find("offsets");
    if (Map == Parsed->end() || !Map->is_object()) {
        return;
    }
    for (const auto& [Key, Value] : Map->items()) {
        if (Offsets.size() >= MaxEntries) {
            break;
        }
        if (Key.size() != 64 || Key.find_first_not_of("0123456789abcdef") != std::string::npos || !Value.is_number_integer()) {
            continue;
        }
        if (const std::int64_t Ms = Normalise(Value.get<std::int64_t>()); Ms != 0) {
            Offsets[Key] = Ms;
        }
    }
}

std::int64_t LyricsOffsetStore::Get(const std::string& VideoId) {
    if (!LyricsCache::IsValidVideoId(VideoId)) {
        return 0;
    }
    std::scoped_lock Lock(Mutex);
    EnsureLoaded();
    const auto It = Offsets.find(KeyFor(VideoId));
    return It == Offsets.end() ? 0 : It->second;
}

Result<std::int64_t> LyricsOffsetStore::Set(const std::string& VideoId, const std::int64_t OffsetMs) {
    if (!LyricsCache::IsValidVideoId(VideoId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    const std::int64_t Value = Normalise(OffsetMs);
    std::scoped_lock Lock(Mutex);
    EnsureLoaded();
    const std::string Key = KeyFor(VideoId);
    if (Value == 0) {
        Offsets.erase(Key);
    } else if (Offsets.contains(Key) || Offsets.size() < MaxEntries) {
        Offsets[Key] = Value;
    } else {
        return MakeError(ErrorCode::InvalidState, "too many lyrics offsets stored");
    }
    nlohmann::json Out = {{"v", 1}, {"offsets", nlohmann::json::object()}};
    for (const auto& [K, Ms] : Offsets) {
        Out["offsets"][K] = Ms;
    }
    const std::string Text = Out.dump();
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    if (Result<void> Written = WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())); !Written) {
        return std::unexpected(Written.error());
    }
    return Value;
}

} // namespace unsignedhx::Lyrics
