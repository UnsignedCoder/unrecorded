#pragma once
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    class MusicApi;

    /**
     * @brief The one-time import of YouTube Music's own history (`FEmusic_history`) into the
     *        separate `imported_history` table (plan 5.9.6, AI_AND_MCP §1 "Backfill", M11).
     *
     * The page is fetched first, then its continuations, **one request at a time** and only through
     * the PageSource (production: MusicApi, so InnerTubeClient's RateLimiter paces every request),
     * with a hard cap of HardPageCap pages.
     *
     * Resumable and idempotent:
     * - after each page, its rows and the new progress (continuation, page count, current section)
     *   are committed in one transaction (HistoryRecorder::StoreImportedPage)
     * - a cancelled or crashed run resumes from the stored continuation; if that token is stale,
     *   it restarts from the first page, and rows already stored (same video and section) are skipped
     * - once Done it is final: Run() refuses to repeat it, and DeleteAll keeps the marker
     *
     * Imported rows are never written to `plays` or rollups, so they're excluded from playtime,
     * stats and Liner Notes (ADR-0120).
     *
     * @note Blocking. Run on a TaskPool worker; honours the stop token between requests.
     */
    class HistoryBackfill {
    public:
        /** @brief Most pages one import may fetch (first page included), whatever the history length. */
        static constexpr int HardPageCap = 20;
        /** @brief Longest stored title, artist, album or section text (bytes). */
        static constexpr std::size_t MaxFieldBytes = 200;

        /** @brief Where pages come from. Each call is exactly one request. */
        struct PageSource {
            /** The first history page. */
            std::function<Result<ShelfPage>(const std::stop_token&)> First;
            /** The page behind a continuation token. */
            std::function<Result<ShelfPage>(const std::string&, const std::stop_token&)> Next;
        };

        /**
         * @param InRecorder The history database the rows go to.
         * @param InSource Page fetchers.
         * @param InMaxPages Page cap for this run, clamped to 1..HardPageCap.
         */
        HistoryBackfill(HistoryRecorder& InRecorder, PageSource InSource, int InMaxPages = HardPageCap);

        /** @brief PageSource over MusicApi (rate-limited InnerTube browse + continuation). */
        static PageSource FromMusicApi(MusicApi& Api);

        /**
         * @brief Runs (or resumes) the import to the end of the history or the page cap.
         * @param Token Checked before every request; a cancel leaves the progress InProgress.
         * @return The final progress. InvalidState if it was already done; Cancelled if stopped;
         *         the fetch error if the first page fails (nothing is marked done then).
         */
        Result<BackfillProgress> Run(const std::stop_token& Token = {});

        /**
         * @brief Rows of one page, in order. Pure; public for tests.
         * @param Page A parsed history page or continuation.
         * @param InOutBucket The section label in effect (a continuation without a title continues it).
         * @param FirstOrdinal Ordinal of the first row.
         */
        static std::vector<ImportedHistoryEntry> EntriesFromPage(const ShelfPage& Page, std::string& InOutBucket, int FirstOrdinal);

        /** @brief The page's continuation: page-level first, then the last shelf's (empty = the end). */
        static std::string NextTokenOf(const ShelfPage& Page);

    private:
        /** The database. */
        HistoryRecorder& Recorder;
        /** Fetchers. */
        PageSource Source;
        /** Page cap for this run. */
        int MaxPages = HardPageCap;
    };
} // namespace unsignedhx
