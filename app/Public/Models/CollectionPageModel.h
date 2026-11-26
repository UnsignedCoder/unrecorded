#pragma once
#include <functional>
#include <optional>
#include <vector>

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief The playlist and album page (plan 7.7, 7.8): header, tracks, in-playlist search,
     *        owner edits, offline download and radio.
     *
     * Set `kind` ("playlist", "album" or "liked") and `sourceId`, and it loads. Rows are the
     * **visible** tracks: all of them, or the ones matching `filter`. Each row carries
     * `sourceIndex` (its position in the full list) and `downloaded`.
     *
     * **In-playlist search (7.7.2, the headline feature).** Typing in `filter` narrows the list
     * instantly, with no network:
     * - a playlist that's in the synced library goes through the engine SearchEngine
     *   (`Engine::SearchLibrary(query, playlistId)`: typo-tolerant, diacritic-folded);
     *   `filterSource` is "library";
     * - anything else (an album, a public playlist) uses a local token filter over title,
     *   artists and album, also diacritic- and case-folded; `filterSource` is "page".
     * Matches keep playlist order. Playing a filtered row plays the whole list from that track.
     *
     * **Owner edits (7.7.3)** exist only when `header.owned` is true (the parser saw the
     * editable header, which YTM sends only to the owner). Each edit applies to the rows at
     * once and goes to `Engine::EditPlaylist`; a failure reloads the playlist and reports
     * through `toast`. Reordering is refused while a filter is active (row positions would be
     * ambiguous).
     *
     * @note Every engine call is injectable (SetLoader, SetLocalSearch, SetMutator,
     *       SetDownloader) so tests run with no engine, no network and no account.
     * @see docs/ui/QT_UI.md (Playlist, album and artist pages)
     */
    class CollectionPageModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString kind READ GetKind WRITE SetKind NOTIFY sourceChanged)
        Q_PROPERTY(QString sourceId READ GetSourceId WRITE SetSourceId NOTIFY sourceChanged)
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        /** title, typeLabel, owner, ownerId, artists, artistsText, year, trackCount, durationLabel, description, thumbnail, playlistId, privacy, owned, explicit, moreShelves. */
        Q_PROPERTY(QVariantMap header READ GetHeader NOTIFY headerChanged)
        /** In-playlist search text. Empty shows every track. */
        Q_PROPERTY(QString filter READ GetFilter WRITE SetFilter NOTIFY filterChanged)
        /** "library" (engine SearchEngine) or "page" (local filter) for the active filter. */
        Q_PROPERTY(QString filterSource READ GetFilterSource NOTIFY filterChanged)
        /** Tracks in the full list (count is the visible rows). */
        Q_PROPERTY(int totalCount READ GetTotalCount NOTIFY headerChanged)
        /** Owner edits are allowed (owned and signed in). */
        Q_PROPERTY(bool editable READ IsEditable NOTIFY headerChanged)
        /** Tracks of the full list pinned for offline use. */
        Q_PROPERTY(int downloadedCount READ GetDownloadedCount NOTIFY downloadsChanged)
        /** A download of this list is queued or running. */
        Q_PROPERTY(bool downloading READ IsDownloading NOTIFY downloadsChanged)

    public:
        /** Header + tracks of a page. */
        struct Loaded {
            QVariantMap Header;
            std::vector<Track> Tracks;
        };
        /** Loads a page: (kind, id) → header + tracks. */
        using LoaderFn = std::function<void(const QString& Kind, const QString& Id, std::function<void(Result<Loaded>)> Done)>;
        /** Library search in one playlist: positions of the hits, or nullopt if the playlist isn't in the library. */
        using LocalSearchFn = std::function<std::optional<std::vector<LibraryHit>>(const QString& Query, const QString& PlaylistId)>;
        /** Sends playlist edits; Done may run on any thread. */
        using MutatorFn = std::function<void(const QString& PlaylistId, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done)>;
        /** Offline download hooks. */
        struct Downloader {
            std::function<void(const std::vector<std::string>& VideoIds)> Download;
            std::function<void(const std::vector<std::string>& VideoIds)> Remove;
            std::function<bool(const std::string& VideoId)> IsDownloaded;
            std::function<bool(const std::string& VideoId)> IsPending;
        };

        explicit CollectionPageModel(QObject* Parent = nullptr);

        QString GetKind() const { return Kind; }
        void SetKind(const QString& Value);
        QString GetSourceId() const { return SourceId; }
        void SetSourceId(const QString& Value);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        QVariantMap GetHeader() const { return Header; }
        QString GetFilter() const { return Filter; }
        void SetFilter(const QString& Value);
        QString GetFilterSource() const { return FilterSource; }
        int GetTotalCount() const { return static_cast<int>(Tracks.size()); }
        bool IsEditable() const;
        int GetDownloadedCount() const { return DownloadedCount; }
        bool IsDownloading() const { return bDownloading; }

        // --- Playback ---
        /** @brief Plays the full list starting at visible row Row. */
        Q_INVOKABLE void playAt(int Row);
        /** @brief Plays every track shuffled. */
        Q_INVOKABLE void shuffleAll();
        /** @brief Starts this playlist's or album's radio (RDAMPL + playlist id). */
        Q_INVOKABLE void startRadio();
        /** @brief Loads again (clears the filter's cached matches). */
        Q_INVOKABLE void reload();

        // --- Offline (7.7.1) ---
        /** @brief Downloads and pins every track that isn't yet. */
        Q_INVOKABLE void download();
        /** @brief Releases the offline pins of this list. */
        Q_INVOKABLE void removeDownload();

        // --- Owner edits (7.7.3) ---
        /** @brief Renames the playlist. */
        Q_INVOKABLE void rename(const QString& Title);
        /** @brief "PUBLIC", "UNLISTED" or "PRIVATE". */
        Q_INVOKABLE void setPrivacy(const QString& Privacy);
        /** @brief Removes the track at visible row Row. */
        Q_INVOKABLE void removeAt(int Row);
        /** @brief Moves visible row From to before row To's position (no filter active). */
        Q_INVOKABLE void move(int From, int To);

        // --- Test seams ---
        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }
        void SetLocalSearch(LocalSearchFn InSearch) { LocalSearch = std::move(InSearch); }
        void SetMutator(MutatorFn InMutator) { Mutator = std::move(InMutator); }
        void SetDownloader(Downloader InDownloader) { Downloads = std::move(InDownloader); RefreshDownloads(); }
        /** @brief Overrides the signed-in check (tests). */
        void SetSignedInCheck(std::function<bool()> InCheck) { SignedIn = std::move(InCheck); emit headerChanged(); }
        /** @brief Shows a page directly (tests). */
        void Show(QVariantMap InHeader, std::vector<Track> InTracks);
        /** @brief The local (non-library) filter: indices of Tracks matching Query, in order. Public for tests. */
        static std::vector<int> FilterTracks(const std::vector<Track>& Tracks, const QString& Query);
        /** @brief Folds case and diacritics ("Beyoncé" → "beyonce"). Public for tests. */
        static QString Fold(const QString& Text);

    signals:
        void sourceChanged();
        void loadingChanged();
        void headerChanged();
        void filterChanged();
        void downloadsChanged();
        /** A non-blocking message (failed edit, download started, ...). */
        void toast(const QString& message);

    private:
        LoaderFn DefaultLoader();
        /** Rebuilds the visible rows from Tracks and Filter. */
        void Rebuild();
        /** Recounts downloaded tracks and the pending state. */
        void RefreshDownloads();
        /** Sends Edits (optimistic rows already applied); reloads on failure. */
        void SendEdits(std::vector<PlaylistEdit> Edits, const QString& What);
        /** Plays Tracks from Index with this page as the context. */
        void PlayFrom(int Index);

        QString Kind;
        QString SourceId;
        bool bLoading = false;
        QString Error;
        QVariantMap Header;
        QString Filter;
        QString FilterSource;
        /** The full list; rows are a filtered view of it. */
        std::vector<Track> Tracks;
        int DownloadedCount = 0;
        bool bDownloading = false;
        /** Ignores replies from an older load. */
        int Generation = 0;
        LoaderFn Loader;
        LocalSearchFn LocalSearch;
        MutatorFn Mutator;
        Downloader Downloads;
        std::function<bool()> SignedIn;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
