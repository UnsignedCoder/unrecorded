#pragma once
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Migration/MigrationTypes.h"

namespace unsignedhx {
    /**
     * @brief Imports Spotify's "Download your data" export (Account > Privacy > Download your
     *        data, the "Account data" package) as a read-only source (ADR-0191).
     *
     * No API, no developer app and no cap: the user downloads the ZIP from Spotify, extracts it
     * and picks the folder (or the files). Two kinds of file are read:
     * - `YourLibrary.json`: `tracks[]` (`artist`, `album`, `track`, `uri`), `albums[]` (`artist`,
     *   `album`, `uri`), `artists[]` (`name`, `uri`); shows, episodes and banned lists are ignored;
     * - `Playlist1.json`, `Playlist2.json`, ...: `playlists[]` with `name`, `description` and
     *   `items[]`, each `track` holding `trackName`, `artistName`, `albumName`, `trackUri` (episodes,
     *   audiobooks and local tracks are counted as skipped).
     * Alternative key spellings seen in older exports (`trackName`/`artistName` in the library
     * file, `title`, `name`) are accepted. The export has no durations or explicit flags, so the
     * matcher scores those signals as unknown.
     *
     * Hardening (the file is the user's, but could be anything): files are only read (never
     * written or run), only by these names and not recursively (a OneDrive placeholder is fine: reading
     * through a link only reads another JSON file), at most 64 files of at most 64 MB each,
     * parsed with ParseJson's depth and size limits, every field type-checked and truncated, at
     * most 20,000 songs per list and 2,000 playlists. A file that isn't one of the two shapes is
     * skipped, not an error. Nothing in it is ever executed, opened or used as a path.
     */
    namespace SpotifyExport {
        /** Largest file read. */
        inline constexpr std::uintmax_t MaxFileBytes = 64ull * 1024 * 1024;
        /** Most files read from one folder. */
        inline constexpr std::size_t MaxFiles = 64;

        /**
         * @brief Reads the export from a folder (its YourLibrary.json and Playlist*.json, not
         *        recursive) or from individually picked files.
         * @return The library (Origin SpotifyExport); NotFound when nothing usable was found.
         */
        Result<SourceLibrary> Import(const std::vector<std::filesystem::path>& FilesOrFolder);

        /** @brief Parses a YourLibrary.json document into Into (pure, for tests). */
        Result<void> ParseLibraryFile(std::string_view Text, SourceLibrary& Into);
        /** @brief Parses a Playlist*.json document into Into (pure, for tests). */
        Result<void> ParsePlaylistFile(std::string_view Text, SourceLibrary& Into);
        /** @brief The id in "spotify:<kind>:<22 base62>", or empty. */
        std::string IdFromUri(std::string_view Uri, std::string_view Kind);
    } // namespace SpotifyExport
} // namespace unsignedhx
