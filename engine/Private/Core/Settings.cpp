#include "engine/Public/Core/Settings.h"

#include <algorithm>
#include <fstream>
#include <string_view>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"

namespace unsignedhx {

namespace {
    /** True for an array whose every element is a string. */
    bool IsStringArray(const nlohmann::json& Node) {
        return Node.is_array() && std::ranges::all_of(Node, [](const nlohmann::json& E) { return E.is_string(); });
    }

    /** A known key and the type check its value must pass. Add every new settings key here. */
    struct KnownKey {
        std::string_view Path;
        bool (*IsValid)(const nlohmann::json&);
    };

    constexpr KnownKey KnownKeys[] = {
        {"schema_version", [](const nlohmann::json& N) { return N.is_number_integer(); }},
        {"ui.theme", [](const nlohmann::json& N) { return N.is_string(); }},
        {"ui.skin", [](const nlohmann::json& N) { return N.is_string(); }},
        {"ui.skins.trusted", IsStringArray},
        // Settings page (7.12). Walking each path also forces "playback", "cache", ... to be objects,
        // which Set() relies on (nlohmann throws when it indexes into a scalar).
        {"playback.quality", [](const nlohmann::json& N) { return N.is_string(); }},
        {"playback.codec", [](const nlohmann::json& N) { return N.is_string(); }},
        {"playback.normalize", [](const nlohmann::json& N) { return N.is_boolean(); }},
        {"playback.crossfade_seconds", [](const nlohmann::json& N) { return N.is_number_integer(); }},
        {"playback.gapless", [](const nlohmann::json& N) { return N.is_boolean(); }},
        {"playback.output_device", [](const nlohmann::json& N) { return N.is_string(); }},
        {"playback.exclusive", [](const nlohmann::json& N) { return N.is_boolean(); }},
        {"cache.max_mb", [](const nlohmann::json& N) { return N.is_number_integer(); }},
        {"library.sync_interval_minutes", [](const nlohmann::json& N) { return N.is_number_integer(); }},
        {"startup.page", [](const nlohmann::json& N) { return N.is_string(); }},
        {"jam.server", [](const nlohmann::json& N) { return N.is_string(); }},
        {"jam.server_url", [](const nlohmann::json& N) { return N.is_string(); }},
        {"jam.server_key", [](const nlohmann::json& N) { return N.is_string(); }},
        {"migration.spotify_client_id", [](const nlohmann::json& N) { return N.is_string(); }},
        {"migration.spotify_port", [](const nlohmann::json& N) { return N.is_number_integer(); }},
        {"logs.levels", [](const nlohmann::json& N) {
             return N.is_object() && std::ranges::all_of(N, [](const nlohmann::json& E) { return E.is_string(); });
         }},
    };

    /**
     * Checks every known key: each segment on its path, if present, must be an object, and the
     * leaf, if present, must have its type. Code reading settings through nlohmann (value(),
     * get<>(), at()) would throw on a mismatch, so a type-confused file is refused at Load().
     */
    bool IsWellTyped(const nlohmann::json& Document) {
        for (const KnownKey& Key : KnownKeys) {
            const nlohmann::json* Node = &Document;
            std::size_t Start = 0;
            bool bPresent = true;
            while (true) {
                const std::size_t Dot = Key.Path.find('.', Start);
                const std::string Segment(Key.Path.substr(Start, Dot == std::string_view::npos ? std::string_view::npos : Dot - Start));
                if (!Node->is_object()) {
                    return false; // a scalar where an object belongs
                }
                const auto It = Node->find(Segment);
                if (It == Node->end()) {
                    bPresent = false;
                    break;
                }
                Node = &*It;
                if (Dot == std::string_view::npos) {
                    break;
                }
                Start = Dot + 1;
            }
            if (bPresent && !Key.IsValid(*Node)) {
                return false;
            }
        }
        return true;
    }
} // namespace

Result<void> Settings::Load(const std::filesystem::path& InFilePath) {
    std::scoped_lock Lock(Mutex);
    FilePath = InFilePath;
    Document = nlohmann::json::object();

    std::error_code Ec;
    if (!std::filesystem::exists(FilePath, Ec)) {
        Document["schema_version"] = CurrentSchemaVersion;
        return {};
    }

    // Settings are small; anything past 4 MB is not a settings file we wrote.
    constexpr std::uintmax_t MaxSettingsBytes = 4ull * 1024 * 1024;
    const std::uintmax_t FileSize = std::filesystem::file_size(FilePath, Ec);
    std::string Text;
    if (!Ec && FileSize <= MaxSettingsBytes) {
        std::ifstream File(FilePath, std::ios::binary);
        if (!File) {
            return MakeError(ErrorCode::IoError, "Settings: cannot open " + FsNoThrow::ToUtf8(FilePath));
        }
        Text.resize(static_cast<std::size_t>(FileSize));
        File.read(Text.data(), static_cast<std::streamsize>(Text.size()));
    }

    // Size/depth-limited, exception-free parse (see Json.h); a corrupt or hostile file is
    // quarantined rather than fatal.
    Result<nlohmann::json> Parsed = (Ec || FileSize > MaxSettingsBytes)
        ? Result<nlohmann::json>(MakeError(ErrorCode::InvalidArgument, "settings file too large"))
        : ParseJson(Text, JsonLimits{.MaxDepth = 64, .MaxBytes = MaxSettingsBytes});
    if (!Parsed || !Parsed->is_object() || !IsWellTyped(*Parsed)) {
        std::filesystem::path Quarantine = FilePath;
        Quarantine += ".corrupt";
        if (Result<void> Moved = SafeFs::Rename(FilePath, Quarantine, true); !Moved) {
            YTM_LOG(LogCore, Warning, "Couldn't quarantine the settings file: {}", Moved.error().ToString());
        }
        YTM_LOG(LogCore, Error, "Settings file was corrupt or had wrongly typed values; moved to settings.json.corrupt and reset to defaults");
        Document["schema_version"] = CurrentSchemaVersion;
        return {};
    }

    Document = std::move(*Parsed);
    Migrate();
    return {};
}

void Settings::Migrate() {
    int Version = Document.value("schema_version", 0);
    if (Version > CurrentSchemaVersion) {
        // Written by a newer build: keep the values, but don't claim to understand them.
        YTM_LOG(LogCore, Warning, "Settings schema v{} is newer than this build (v{}); unknown keys are kept as-is", Version, CurrentSchemaVersion);
        return;
    }
    // Each migration step upgrades exactly one version: `if (Version == N) { ...; Version = N + 1; }`.
    if (Version == 0) {
        // v0 -> v1: first versioned format; nothing to transform.
        Version = 1;
    }
    Document["schema_version"] = Version;
}

Result<void> Settings::Save() const {
    std::scoped_lock Lock(Mutex);
    if (FilePath.empty()) {
        return MakeError(ErrorCode::InvalidState, "Settings: Save() before Load()");
    }

    // Durable and link-safe (temp + flush + rename by handle, SafeFs rules; M0-10).
    const std::string Text = Document.dump(2);
    if (Result<void> Written = WriteFileAtomic(FilePath, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())); !Written) {
        return MakeError(ErrorCode::IoError, "Settings: cannot save: " + Written.error().Message);
    }
    return {};
}

nlohmann::json Settings::GetSnapshot() const {
    std::scoped_lock Lock(Mutex);
    return Document;
}

const nlohmann::json* Settings::Find(const std::string_view Key) const {
    const nlohmann::json* Node = &Document;
    std::size_t Start = 0;
    while (Start <= Key.size()) {
        const std::size_t Dot = Key.find('.', Start);
        const std::string Segment(Key.substr(Start, Dot == std::string_view::npos ? std::string_view::npos : Dot - Start));
        if (!Node->is_object()) {
            return nullptr;
        }
        const auto It = Node->find(Segment);
        if (It == Node->end()) {
            return nullptr;
        }
        Node = &*It;
        if (Dot == std::string_view::npos) {
            break;
        }
        Start = Dot + 1;
    }
    return Node;
}

nlohmann::json& Settings::FindOrCreate(const std::string_view Key) {
    nlohmann::json* Node = &Document;
    std::size_t Start = 0;
    while (true) {
        const std::size_t Dot = Key.find('.', Start);
        const std::string Segment(Key.substr(Start, Dot == std::string_view::npos ? std::string_view::npos : Dot - Start));
        if (!Node->is_object()) {
            *Node = nlohmann::json::object(); // a scalar in the way of a deeper key is replaced
        }
        Node = &(*Node)[Segment];
        if (Dot == std::string_view::npos) {
            return *Node;
        }
        Start = Dot + 1;
    }
}

} // namespace unsignedhx
