#pragma once
#include <functional>

#include <QString>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief "Related" shelves for the Now Playing view (plan 7.2).
     *
     * Rows are shelves (same keys as ShelfPageModel: title, strapline, moreBrowseId, cards,
     * tracks). Loading is lazy: nothing is fetched until `active` is true (the tab is shown),
     * and each video id is fetched at most once while it stays current, so flipping tabs never
     * re-requests (account safety: Engine::GetRelated costs two rate-limited requests).
     * A track without a related page shows an empty model, not an error. After an error,
     * only reload() tries again (no automatic retry loop).
     *
     * @note The loader is injectable for tests; by default it calls Engine::GetRelated.
     */
    class RelatedModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        /** The track to show related content for. */
        Q_PROPERTY(QString videoId READ GetVideoId WRITE SetVideoId NOTIFY videoIdChanged)
        /** Load only while true (the Related tab is visible). */
        Q_PROPERTY(bool active READ IsActive WRITE SetActive NOTIFY activeChanged)
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        /** True once the current video id's page arrived (distinguishes "empty" from "not loaded yet"). */
        Q_PROPERTY(bool loaded READ IsLoaded NOTIFY loadingChanged)

    public:
        /** Fetches the related page of a video id; Done runs on any thread. */
        using LoaderFn = std::function<void(const QString& VideoId, std::function<void(Result<ShelfPage>)> Done)>;

        explicit RelatedModel(QObject* Parent = nullptr);

        QString GetVideoId() const { return VideoId; }
        void SetVideoId(const QString& Value);
        bool IsActive() const { return bActive; }
        void SetActive(bool bValue);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        bool IsLoaded() const { return !LoadedFor.isEmpty() && LoadedFor == VideoId; }

        /** @brief Fetches again (retry after an error). */
        Q_INVOKABLE void reload();

        /** @brief Replaces the loader (tests). */
        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }

    signals:
        void videoIdChanged();
        void activeChanged();
        void loadingChanged();

    private:
        /** Loads if active, a video id is set, and it isn't loaded, loading or failed yet. */
        void MaybeLoad();

        /** Current track. */
        QString VideoId;
        /** The tab is visible. */
        bool bActive = false;
        /** A request is in flight. */
        bool bLoading = false;
        /** Last error for VideoId (empty if none). */
        QString Error;
        /** Video id whose page the rows show. */
        QString LoadedFor;
        /** Video id of the request in flight. */
        QString LoadingFor;
        /** Fetches a page. */
        LoaderFn Loader;
    };
} // namespace unsignedhx
