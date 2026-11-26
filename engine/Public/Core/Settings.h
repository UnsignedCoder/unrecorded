#pragma once
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief JSON-backed user settings with dotted-key access and versioned migrations.
     *
     * Keys are dotted paths ("playback.quality", "cache.max_bytes"). Get() takes a
     * default, so a missing or wrong-typed value never crashes the app; it just falls
     * back. Saves are atomic (write a temp file, then rename), so a crash mid-save
     * can't corrupt the file.
     *
     * @note Thread-safe. Settings are read from engine workers and written from the UI.
     * @see Paths::GetSettingsFile
     */
    class Settings {
    public:
        /** Current settings schema version. Bump it and add a step in Migrate() when keys change. */
        static constexpr int CurrentSchemaVersion = 1;

        /**
         * @brief Loads settings from disk, migrating old versions.
         *
         * A missing file yields defaults (empty object at the current version). A corrupt
         * file, or one where a known key has the wrong type (e.g. `"ui": "x"` or a string
         * `schema_version`, which made nlohmann throw at startup before M6), is moved aside
         * to `<name>.corrupt` and replaced with defaults, so one bad write never bricks startup.
         * @param InFilePath settings.json location.
         */
        Result<void> Load(const std::filesystem::path& InFilePath);

        /** @brief Atomically writes the current settings to the loaded path. */
        Result<void> Save() const;

        /**
         * @brief Reads a value at a dotted key.
         * @param Key Dotted path, e.g. "playback.crossfade_seconds".
         * @param Default Returned when the key is missing or holds the wrong type.
         */
        template <typename T>
        T Get(std::string_view Key, T Default) const {
            std::scoped_lock Lock(Mutex);
            const nlohmann::json* Node = Find(Key);
            if (!Node) {
                return Default;
            }
            try {
                return Node->get<T>();
            } catch (const nlohmann::json::exception&) {
                // Wrong type in the file (hand-edited?): fall back rather than propagate.
                return Default;
            }
        }

        /**
         * @brief Writes a value at a dotted key, creating intermediate objects.
         * @note Doesn't save. Call Save() (the UI batches edits).
         */
        template <typename T>
        void Set(std::string_view Key, const T& Value) {
            std::scoped_lock Lock(Mutex);
            FindOrCreate(Key) = Value;
        }

        /** @brief Copy of the whole document (for the settings UI / diagnostics). */
        nlohmann::json GetSnapshot() const;

    private:
        /** Applies migration steps from the stored schema_version up to CurrentSchemaVersion. */
        void Migrate();
        /** Walks a dotted path; null if any segment is missing. Caller holds Mutex. */
        const nlohmann::json* Find(std::string_view Key) const;
        /** Walks a dotted path, creating objects as needed. Caller holds Mutex. */
        nlohmann::json& FindOrCreate(std::string_view Key);

        /** Guards Document. */
        mutable std::mutex Mutex;
        /** The settings tree. */
        nlohmann::json Document = nlohmann::json::object();
        /** Where Load() read from and Save() writes to. */
        std::filesystem::path FilePath;
    };
} // namespace unsignedhx
