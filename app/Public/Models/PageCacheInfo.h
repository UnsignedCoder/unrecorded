#pragma once
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

namespace unsignedhx {
    /**
     * @brief Tells the shell whether a route opens from a cache (ADR-0182), so the frames before
     *        the page exists show no skeleton for a page that will not load visibly.
     *
     * Shelf pages ask the engine's per-identity page cache, playlists and albums the shared
     * CollectionStore and the synced library; the library page is always local. Everything else
     * (search, an artist never opened) is "not cached" and keeps PagePlaceholder's skeletons.
     *
     * @note GUI thread only. Cheap: lookups in memory, no I/O.
     * @see docs/ui/QT_UI.md (Cached pages and animated refreshes)
     */
    class PageCacheInfo : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

    public:
        explicit PageCacheInfo(QObject* Parent = nullptr);

        /**
         * @brief True if the route renders from cached data at once.
         * @param Page The router's page name ("home", "playlist", ...).
         * @param Props The route's props (browseId, playlistId, ...).
         */
        Q_INVOKABLE bool isCached(const QString& Page, const QVariantMap& Props) const;
    };
} // namespace unsignedhx
