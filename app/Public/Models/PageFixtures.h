#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <QJsonObject>
#include <QString>

#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Cache/PageCache.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief Made-up shelf pages, search results and suggestions for when there is no engine:
     *        the phone preview (ADR-0285) and the QML tests (ADR-0300).
     *
     * The real page models (ShelfPageModel, ChartsPageModel, SearchSuggestionsModel) ask here
     * **only when AppContext has no engine and fixtures were installed**. The app always has an
     * engine and never installs any, so nothing changes there; the preview installs its bundled
     * file and a QML test installs its own through the test runner's `ytmFixtures` object. This
     * is the same data path as the app (model, diff, cache-first rules), fed from a file instead
     * of InnerTube: no network, no account.
     *
     * The document (canonical cache JSON, `ToJson(ShelfPage)`; see `app/resources/mobile-preview/fixtures.json`):
     * - `browse`: browseId → page; `browseId|params` for a chip or a mood; `*` for any other browse.
     * - `continuations`: token → page (more shelves).
     * - `cached`: browse keys the page cache "has" (shown at once, then refreshed if stale).
     * - `cachedAgeMs`: how old those cached copies are (default 10 minutes: stale, so a refresh runs).
     * - `search`: one results page. A query keeps the cards and songs whose title, subtitle or
     *   artists contain every query word; chips (`search.chips`) keep the shelf named like the chip.
     * - `suggestions`: strings; a prefix keeps those that contain it.
     * - `library`: songs (track JSON) for the instant library matches.
     * - `delayMs`: how long a reply takes (default 350 ms), so skeletons and spinners can be seen.
     * - `fail`: keys that answer with an error (`browse:<id>`, `search`), for error states.
     */
    class PageFixtures {
    public:
        /** @brief Installs a fixture document (replaces any installed one). */
        static void Install(const QJsonObject& Document);
        /** @brief Reads and installs a fixture file (a resource path works). False if unreadable. */
        static bool InstallFile(const QString& Path);
        /** @brief Removes the fixtures: the models answer "no engine" again. */
        static void Clear();
        /** @brief True if fixtures are installed and there is no engine (the only time they are used). */
        static bool Active();

        /** @brief Answers a ShelfPageModel load, later (after `delayMs`), on the GUI thread. */
        static void Browse(const QString& Key, const QString& Params, const QString& Continuation, bool bSearch,
                           std::function<void(Result<ShelfPage>, std::optional<Card>)> Done);
        /** @brief The "page cache" copy of a browse page, if the document lists it under `cached`. */
        static std::optional<CachedShelfPage> Cached(const QString& BrowseId, const QString& Params);
        /** @brief Answers a suggestion fetch, later, on the GUI thread. */
        static void Suggest(const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done);
        /** @brief Library songs matching Query (instant). */
        static std::vector<LibraryHit> LibraryMatches(const std::string& Query);
        /** @brief Number of loads answered since Install (tests: proves debounce and refreshes). */
        static int RequestCount();
    };
} // namespace unsignedhx
