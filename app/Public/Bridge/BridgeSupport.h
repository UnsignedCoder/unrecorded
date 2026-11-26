#pragma once
#include <functional>
#include <utility>

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include "engine/Public/Api/EngineApi.h"

namespace unsignedhx {
    /**
     * @brief Where the bridges find the engine. main() sets it before QML loads and clears it
     *        after QML is gone.
     *
     * QML singletons are created by the QML engine through `create()`, so they can't take
     * constructor arguments. This is the one seam. Tests set their own Engine (or none).
     */
    class AppContext {
    public:
        static Engine* GetEngine() { return Instance; }
        static void SetEngine(Engine* InEngine) { Instance = InEngine; }

    private:
        static inline Engine* Instance = nullptr;
    };

    /**
     * @brief Runs Work on the GUI thread, later, and only if the guarded object still exists.
     *
     * Every engine completion and event arrives on an engine worker thread. This is how
     * they cross to the GUI thread (plan 6.2.2).
     *
     * The guard must be created **on the GUI thread, when the request is made** (capture
     * `Self = QPointer<QObject>(this)` in the callback), never from `this` on the worker: by
     * then the object may be gone, and building a QPointer from a dangling pointer is
     * undefined behaviour. The work is posted to the application object (always alive) and
     * the guard is checked only on the GUI thread, where deletion also happens.
     */
    template <typename F>
    void PostToGui(const QPointer<QObject>& Guard, F&& Work) {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [Guard, Work = std::forward<F>(Work)]() mutable {
                if (Guard) {
                    Work();
                }
            },
            Qt::QueuedConnection);
    }

    /** @brief UTF-8 std::string → QString. */
    inline QString Q(const std::string& Text) {
        return QString::fromUtf8(Text.data(), static_cast<qsizetype>(Text.size()));
    }

    /** @brief QString → UTF-8 std::string. */
    inline std::string S(const QString& Text) {
        const QByteArray Utf8 = Text.toUtf8();
        return std::string(Utf8.constData(), static_cast<std::size_t>(Utf8.size()));
    }

    /** @brief Engine models as QML values (plain maps, so QML and skins read them directly). */
    namespace Convert {
        QVariantMap ToVariant(const ArtistRef& Value);
        QVariantList ToVariant(const std::vector<ArtistRef>& Values);
        /** Keys: videoId, title, artists[{id,name}], artistsText, albumId, albumName, duration (s), durationLabel, explicit, thumbnail, setVideoId, like, available. */
        QVariantMap ToVariant(const Track& Value);
        QVariantList ToVariant(const std::vector<Track>& Values);
        /** Keys: kind, title, subtitle, browseId, browseParams, videoId, playlistId, thumbnail, artists, year, explicit. */
        QVariantMap ToVariant(const Card& Value);
        /** Keys: title, strapline, moreBrowseId, moreBrowseParams, cards[], tracks[]. */
        QVariantMap ToVariant(const Shelf& Value);
        /** @brief Inverse of ToVariant(Track) for the fields playback needs (QML passes tracks back to play them). */
        Track TrackFromVariant(const QVariantMap& Value);
        /** @brief "Artist A, Artist B". */
        QString ArtistsText(const std::vector<ArtistRef>& Artists);
        /** @brief PlayerState as a QML-friendly string ("playing", "paused", ...). */
        QString StateName(PlayerState State);
    } // namespace Convert
} // namespace unsignedhx
