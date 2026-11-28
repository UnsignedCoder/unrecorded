#pragma once
#include <filesystem>
#include <map>
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Migration/MigrationTypes.h"

namespace unsignedhx {
    /**
     * @brief Remembers every match verdict, so a re-run (or a resumed job, or the sync) never
     *        searches YouTube Music again for a song it already looked up (ADR-0193).
     *
     * Keys are SourceTrack::Key() (`sp:<spotify id>` or `x:<hash>`) for the Spotify-to-YouTube
     * direction; a separate video id -> Spotify track id map holds the reverse direction the sync
     * uses (a song added on YouTube Music, looked up on Spotify).
     * A verdict the user made in the review list (bUserChosen, bSkipped) is never overwritten by
     * an automatic one. Persisted as `migration/matches.json` (atomic writes, validated on load:
     * a broken file is the same as none).
     *
     * @note Not thread-safe: owned and used by the migration worker only.
     */
    class MatchCache {
    public:
        /** @param InFile `<DataDir>/migration/matches.json`. */
        explicit MatchCache(std::filesystem::path InFile);

        /** @brief Reads the file (missing or invalid = empty). */
        void Load();
        /** @brief Writes the file if anything changed. */
        Result<void> Save();

        /** @brief The verdict for a key, if known. */
        std::optional<MatchOutcome> Get(const std::string& Key) const;
        /** @brief The verdict for a key without a copy (null if unknown); valid until the next Put or Load. */
        const MatchOutcome* Find(const std::string& Key) const;
        /** @brief Stores an automatic verdict (ignored when the user already decided this key). */
        void Put(const std::string& Key, const MatchOutcome& Outcome);
        /** @brief Stores the user's decision (a picked video id, or skip). */
        void PutUserChoice(const std::string& Key, const std::string& VideoId, bool bSkip);

        /** @brief Reverse direction: the Spotify track id a YouTube Music song maps to ("" = searched, none). */
        std::optional<std::string> GetSpotifyFor(const std::string& VideoId) const;
        /** @brief Stores a reverse verdict. */
        void PutSpotifyFor(const std::string& VideoId, const std::string& SpotifyId);

        /** @brief Every forward verdict (review list, counts). */
        const std::map<std::string, MatchOutcome>& All() const { return Forward; }
        /** @brief Drops everything (and the file). */
        void Clear();

    private:
        /** Where it is stored. */
        std::filesystem::path File;
        /** Spotify key -> verdict. */
        std::map<std::string, MatchOutcome> Forward;
        /** YouTube Music video id -> Spotify track id ("" = none found). */
        std::map<std::string, std::string> Reverse;
        /** Unsaved changes. */
        bool bDirty = false;
    };
} // namespace unsignedhx
