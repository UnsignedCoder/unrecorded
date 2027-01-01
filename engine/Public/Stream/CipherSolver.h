#pragma once
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class JsSandbox;

    /**
     * @brief Solves YouTube's signature (`s`) and throttling (`n`) challenges for one player version.
     *
     * Uses the vendored yt-dlp-ejs 0.8.0 solver (ADR-0016), which AST-locates the URL-building
     * function in base.js instead of relying on brittle regexes. Everything runs inside
     * JsSandbox: the engine never evaluates YouTube's JavaScript or the solver itself.
     *
     * Flow: PreparePlayer() parses base.js once per player id and keeps the preprocessed
     * player inside the sandbox (and on disk, so a restart skips the slow parse). Solve()
     * then batches every challenge for a track into a single sandbox call.
     *
     * @note The solver bundle's SHA-256 is verified before it is ever loaded; a mismatch
     *       (tampered install) refuses to run.
     * @see JsSandbox, docs/engine/STREAM_RESOLVER.md
     */
    class CipherSolver {
    public:
        /**
         * @param InSandbox The sandbox to run in (outlives this object).
         * @param InSolverDir Folder holding core.min.js and lib.min.js.
         * @param InCacheDir Folder for preprocessed players (empty = no disk cache).
         */
        CipherSolver(JsSandbox& InSandbox, std::filesystem::path InSolverDir, std::filesystem::path InCacheDir = {});

        /**
         * @brief Makes the solver ready for a player version (no-op if it already is).
         * @param PlayerId e.g. "b485e332" (validated: [0-9a-zA-Z_-]{1,32}).
         * @param BaseJs The player's base.js text; only read if no cached preprocessing exists.
         */
        Result<void> PreparePlayer(const std::string& PlayerId, const std::string& BaseJs);

        /** @brief True if PreparePlayer succeeded for this id (with or without base.js). */
        bool IsPrepared(const std::string& PlayerId) const;

        /** @brief One solved challenge batch: input value -> output value per type. */
        struct Solutions {
            /** Deciphered signatures, keyed by the `s` value from signatureCipher. */
            std::map<std::string, std::string> Sig;
            /** Transformed n values, keyed by the original `n` query parameter. */
            std::map<std::string, std::string> N;
        };

        /**
         * @brief Solves all challenges for the prepared player in one sandbox round trip.
         * @return Solutions with an entry for every input, or an error if any failed.
         */
        Result<Solutions> Solve(const std::vector<std::string>& SigChallenges, const std::vector<std::string>& NChallenges);

        /** @brief Expected SHA-256 of the vendored solver files (lower-case hex). */
        static constexpr const char* CoreSha256 = "18da6ce0758b416e7ae645084f4f8801f9f9d59d6c477c05eaa0ff94ebd8cc00";
        /** @copydoc CoreSha256 */
        static constexpr const char* LibSha256 = "c55987fe697e5b9ee18830163f7af85327e9bb5c3e674b969d38c8d205eaa577";

        /** @brief Default solver folder: `ejs/` next to the running executable. */
        static std::filesystem::path DefaultSolverDir();

        /**
         * @brief True if Id is a plausible player id: 1 to 32 of `[0-9A-Za-z_-]`.
         *
         * The id comes from YouTube's ytcfg and becomes part of cache file names
         * (`<id>.pp.js`, `<id>.sts`), so it is checked before any path is built from it:
         * `..`, separators, drive letters and NTFS stream names (`:`) all fail.
         * @param Id Candidate player id.
         */
        static bool IsValidPlayerId(std::string_view Id);

    private:
        /** Forgets the prepared player, in memory and its on-disk cache (caller holds Mutex). */
        void DropPreparedLocked();
        Result<void> LoadSolverLocked();
        /** Loads the solver and adopts PlayerId's cached preprocessing; NotFound if none is cached (caller holds Mutex). */
        Result<void> AdoptCachedLocked(const std::string& PlayerId);
        /**
         * The box was replaced since the player was prepared (timeout, crash, Android's idle
         * unbind): puts solver and player back from the disk cache, or forgets the player (caller holds Mutex).
         */
        Result<void> ReadoptLocked();

        /** The sandbox all JS runs in. */
        JsSandbox& Sandbox;
        /** Where core.min.js / lib.min.js live. */
        std::filesystem::path SolverDir;
        /** Disk cache for preprocessed players; empty disables it. */
        std::filesystem::path CacheDir;
        /** Player id whose preprocessed code is currently loaded in the sandbox. */
        std::string LoadedPlayerId;
        /** JsSandbox::CurrentBox() when LoadedPlayerId was loaded into it. */
        std::uint64_t PreparedBox = 0;
        /** Guards all state; sandbox calls are serialised anyway. */
        mutable std::mutex Mutex;
    };
} // namespace unsignedhx
