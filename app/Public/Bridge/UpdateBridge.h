#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {

    class Engine;

    /**
     * @brief The update check for QML (9.10.3): QML singleton `Updates`.
     *
     * Runs Engine::CheckForUpdate and exposes what it found. It only notifies: the one action
     * is openReleasePage(), which opens the validated GitHub release page in the user's
     * browser (through ExternalUrlGuard). Nothing is downloaded, verified or run here, so there
     * is no update channel to hijack (ADR-0061).
     *
     * The daily check is driven from Main.qml while the `updates.check` setting is on (default
     * on); the engine itself enforces "at most once per 24 h" across restarts.
     *
     * @note GUI thread only; engine completions are posted back with PostToGui.
     */
    class UpdateBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Updates)
        QML_SINGLETON
        /** True when a newer release exists (and the banner wasn't dismissed). */
        Q_PROPERTY(bool available READ IsAvailable NOTIFY changed)
        /** The newer version ("1.2.0"), or empty. */
        Q_PROPERTY(QString latestVersion READ GetLatestVersion NOTIFY changed)
        /** A request is in flight. */
        Q_PROPERTY(bool checking READ IsChecking NOTIFY changed)
        /** One line for Settings: "Up to date", "Couldn't check: ...", or empty before the first check. */
        Q_PROPERTY(QString status READ GetStatus NOTIFY changed)

    public:
        /** @param InEngine The engine (null in QML tests: checks then report "unavailable"). */
        explicit UpdateBridge(Engine* InEngine, QObject* Parent = nullptr);
        /** @brief QML singleton factory (uses AppContext's engine). */
        static UpdateBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief See `available`. */
        bool IsAvailable() const { return !LatestVersion.isEmpty() && !bDismissed; }
        /** @brief See `latestVersion`. */
        QString GetLatestVersion() const { return LatestVersion; }
        /** @brief See `checking`. */
        bool IsChecking() const { return bChecking; }
        /** @brief See `status`. */
        QString GetStatus() const { return Status; }

        /**
         * @brief Starts a check.
         * @param bForce True for "Check now" (ignores the daily limit), false for the scheduled one.
         */
        Q_INVOKABLE void check(bool bForce);
        /** @brief Opens the release page in the browser; refuses anything but our GitHub release URL. */
        Q_INVOKABLE bool openReleasePage() const;
        /** @brief Hides the banner until the next check finds a newer version. */
        Q_INVOKABLE void dismiss();

    signals:
        /** @brief Any property changed. */
        void changed();

    private:
        /** Not owned. */
        Engine* EngineRef = nullptr;
        /** The newer version, or empty. */
        QString LatestVersion;
        /** Its release page (validated by UpdateChecker, checked again before opening). */
        QString PageUrl;
        /** The status line. */
        QString Status;
        /** A request is in flight. */
        bool bChecking = false;
        /** The user closed the banner for this version. */
        bool bDismissed = false;
    };

} // namespace unsignedhx
