#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The search box's dropdown (plan 7.9.1): network suggestions, recent searches and
     *        instant library matches.
     *
     * Set `query` as the user types. Suggestions are fetched through the engine (its
     * RateLimiter applies), and the model adds its own restraint on top:
     * - **debounce:** a fetch starts only after `debounceMs` without a keystroke
     * - **one in flight:** while a fetch runs, newer text waits; when the reply lands, only the
     *   latest text is fetched (intermediate prefixes are never requested)
     * - **cache:** answers are kept per normalised prefix (64 entries), so backspacing or
     *   retyping costs nothing
     * - **stale replies** for text that is no longer in the box are cached but not shown
     *
     * Recent searches are stored locally in settings.json (`search.recent`, newest first, at
     * most 20) and are clearable one by one or all at once. Writes happen off the GUI thread.
     *
     * @note Fetcher, library search and settings path are injectable for tests.
     */
    class SearchSuggestionsModel : public QObject {
        Q_OBJECT
        QML_ELEMENT
        /** The text in the search box. */
        Q_PROPERTY(QString query READ GetQuery WRITE SetQuery NOTIFY queryChanged)
        /** Network suggestions for `query` (strings). */
        Q_PROPERTY(QStringList suggestions READ GetSuggestions NOTIFY suggestionsChanged)
        /** Recent searches, newest first; filtered by `query` when it is not empty. */
        Q_PROPERTY(QStringList recent READ GetRecent NOTIFY recentChanged)
        /** Up to 4 library songs matching `query` (track maps), instant and local. */
        Q_PROPERTY(QVariantList libraryMatches READ GetLibraryMatches NOTIFY libraryMatchesChanged)
        /** A suggestion fetch is running. */
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        /** Debounce before a fetch (ms). */
        Q_PROPERTY(int debounceMs READ GetDebounceMs WRITE SetDebounceMs NOTIFY queryChanged)

    public:
        /** Fetches suggestions for a prefix; Done may be called on any thread. */
        using FetchFn = std::function<void(const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done)>;
        /** Instant library search: query → hits. */
        using LibrarySearchFn = std::function<std::vector<LibraryHit>(const std::string& Query)>;

        explicit SearchSuggestionsModel(QObject* Parent = nullptr);
        /**
         * @brief Test constructor: no engine.
         * @param InFetch Suggestion fetcher.
         * @param InSettingsFile Where recent searches live (empty = memory only).
         */
        SearchSuggestionsModel(FetchFn InFetch, std::filesystem::path InSettingsFile, QObject* Parent = nullptr);

        QString GetQuery() const { return Query; }
        void SetQuery(const QString& Value);
        QStringList GetSuggestions() const { return Suggestions; }
        QStringList GetRecent() const;
        QVariantList GetLibraryMatches() const { return LibraryMatches; }
        bool IsLoading() const { return bInFlight; }
        int GetDebounceMs() const { return Debounce.interval(); }
        void SetDebounceMs(int Value) { Debounce.setInterval(Value); }

        /** @brief Records a submitted search (moves it to the top). */
        Q_INVOKABLE void addRecent(const QString& Text);
        /** @brief Forgets one recent search. */
        Q_INVOKABLE void removeRecent(const QString& Text);
        /** @brief Forgets every recent search. */
        Q_INVOKABLE void clearRecent();

        /** @brief Replaces the library search (tests). */
        void SetLibrarySearch(LibrarySearchFn InSearch) { LibrarySearch = std::move(InSearch); }
        /** @brief Number of fetches started (tests: proves debounce and coalescing). */
        int GetFetchCount() const { return FetchCount; }
        /** @brief Blocks until pending settings writes are done (tests, shutdown). */
        static void WaitForWrites();

    signals:
        void queryChanged();
        void suggestionsChanged();
        void recentChanged();
        void libraryMatchesChanged();
        void loadingChanged();

    private:
        /** Starts a fetch for the current text unless cached or one is in flight. */
        void FetchLatest();
        void ShowCached(const QString& Key);
        void LoadRecent();
        void PersistRecent() const;
        static QString KeyOf(const QString& Text);

        QString Query;
        QStringList Suggestions;
        QStringList Recent;
        QVariantList LibraryMatches;
        /** Normalised prefix → suggestions. */
        QHash<QString, QStringList> Cache;
        /** Insertion order of Cache keys (oldest first) for eviction. */
        QStringList CacheOrder;
        bool bInFlight = false;
        int FetchCount = 0;
        QTimer Debounce;
        FetchFn Fetch;
        LibrarySearchFn LibrarySearch;
        std::filesystem::path SettingsFile;
    };

    /**
     * @brief Local listening history for the History page (plan 7.10), grouped by day.
     *
     * Rows: track keys (TrackRoleKeys()) plus `instanceId`, `startedAt` (Unix s), `dayKey`
     * (local day number), `dayLabel` ("Today", "Yesterday", weekday, or a date), `timeLabel`
     * ("14:05"), `completed`, `skipped`, `source`. The data is the engine's HistoryRecorder
     * (`listening.db`, local SQLite; works signed out). `remove(i)` deletes one play and
     * `clearAll()` wipes the history through the engine's residue-free delete APIs (M6).
     * Reloads when a play ends, so the page stays current.
     *
     * Thumbnails: the play log stores no artwork, so a row takes the library's thumbnail for
     * that video when there is one, else the standard `i.ytimg.com/vi/<id>/` still (the id is
     * validated as an 11-character video id first).
     *
     * @note Loader, deleter and clock are injectable for tests.
     */
    class HistoryModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        /** One-time YouTube Music history import (5.9.6): "unavailable", "notStarted", "running", "interrupted" or "done". */
        Q_PROPERTY(QString importState READ GetImportState NOTIFY importChanged)
        /** Rows the import brought in (kept apart from plays; never counted in stats). */
        Q_PROPERTY(int importedCount READ GetImportedCount NOTIFY importChanged)

    public:
        using LoaderFn = std::function<void(int Limit, std::function<void(Result<std::vector<PlayRecord>>)> Done)>;
        /** Deletes one play (non-empty id) or everything (empty id). */
        using DeleterFn = std::function<void(const QString& InstanceId, std::function<void(Result<void>)> Done)>;

        explicit HistoryModel(QObject* Parent = nullptr);
        /** @brief Test constructor: no engine. */
        HistoryModel(LoaderFn InLoader, DeleterFn InDeleter, QObject* Parent = nullptr);

        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }

        Q_INVOKABLE void reload();
        /** @brief Deletes the play in row Index (removed from the list at once; restored on failure by a reload). */
        Q_INVOKABLE void remove(int Index);
        /** @brief Deletes all listening history. */
        Q_INVOKABLE void clearAll();
        /** @brief Plays the history from row Index onward (newest to oldest, as listed). */
        Q_INVOKABLE void playAt(int Index);
        /** @brief Starts (or resumes) the one-time YouTube Music history import; only ever on the user's click. */
        Q_INVOKABLE void importFromYouTube();
        /** @brief Reads the import's state again. */
        Q_INVOKABLE void refreshImport();

        QString GetImportState() const { return ImportState; }
        int GetImportedCount() const { return ImportedCount; }

        /** @brief Shows records directly (tests). */
        void Show(const std::vector<PlayRecord>& Plays);
        /** @brief Fixes "now" for day labels (tests); 0 = the real clock. */
        void SetNow(std::int64_t UnixSeconds, int UtcOffsetMinutes) { NowOverride = UnixSeconds; NowOffsetMinutes = UtcOffsetMinutes; }

    signals:
        void loadingChanged();
        /** A delete finished (ok, message) for the toast. */
        void deleted(bool ok, const QString& message);
        /** importState or importedCount changed. */
        void importChanged();
        /** The import finished or failed (message for the toast). */
        void importFinished(bool ok, const QString& message);

    private:
        void Subscribe(EventBus& Bus);
        /** Applies an engine status to importState/importedCount. */
        void ApplyImportStatus(const HistoryImportStatus& Status);
        /** Import state for QML. */
        QString ImportState = QStringLiteral("unavailable");
        /** Imported rows. */
        int ImportedCount = 0;
        LoaderFn Loader;
        DeleterFn Deleter;
        Engine* EngineRef = nullptr;
        bool bLoading = false;
        QString Error;
        int Generation = 0;
        std::int64_t NowOverride = 0;
        int NowOffsetMinutes = 0;
        QTimer ReloadSoon;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
