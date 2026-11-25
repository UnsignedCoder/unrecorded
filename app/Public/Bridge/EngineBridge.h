#pragma once
#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace unsignedhx {
    /**
     * @brief The QML-facing facade over the engine (Phase 0: version and paths only).
     *
     * Every engine capability the UI needs is exposed through bridge QObjects like this
     * one, never by QML reaching into engine types. That keeps `engine/` Qt-free and
     * gives skins a documented, stable surface (docs/ui/THEMING_AND_SKINS.md).
     *
     * @note Engine events arrive on worker threads. When the bridge starts subscribing
     *       to the EventBus (Phase 6), it must re-post every event to the GUI thread with
     *       a queued invocation before touching properties.
     * @see docs/ui/QT_UI.md, docs/ENGINE_API.md
     */
    class EngineBridge : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        /** Engine version string, from CMake's project(VERSION). */
        Q_PROPERTY(QString engineVersion READ GetEngineVersion CONSTANT)
        /** Folder holding the logs, shown in About and Settings. */
        Q_PROPERTY(QString logsDirectory READ GetLogsDirectory CONSTANT)

    public:
        explicit EngineBridge(QObject* Parent = nullptr);

        /** @brief Engine version string. */
        QString GetEngineVersion() const;
        /** @brief Absolute path of the log folder. */
        QString GetLogsDirectory() const;
    };
} // namespace unsignedhx
