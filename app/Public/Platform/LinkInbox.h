#pragma once
#include <QList>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    /**
     * @brief Where links and shared text from outside the app wait for the phone shell
     *        (ROADMAP 14.2.4, ADR-0320).
     *
     * Android's MainActivity hands every VIEW and SEND intent (cold start and onNewIntent) to
     * Post(), from any thread. Post() moves to the GUI thread, LinkIntake::Decide turns the text
     * into an action, and the action is either emitted at once (`linkAction`) or kept until the
     * shell calls `ready()`: a cold-start link arrives before any QML exists. At most
     * MaxPending actions wait; older ones are dropped (the user tapped several links while the
     * app was starting: the last one is what they want).
     *
     * The shell (MLinkIntake.qml) acts on `route` at once and shows a sheet for everything else:
     * nothing from an intent plays, joins or searches on its own (ADR-0076).
     *
     * Logs only the action kind and the refusal reason, never the link or the text.
     *
     * Threading: Post() from any thread; everything else on the GUI thread.
     */
    class LinkInbox : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON
        /** Actions waiting for ready(). */
        Q_PROPERTY(int pending READ GetPending NOTIFY changed)
        /** The shell called ready(): actions are emitted as they arrive. */
        Q_PROPERTY(bool isReady READ IsReady NOTIFY changed)
        /** The last action emitted (the Android placeholder page and tests show it). */
        Q_PROPERTY(QVariantMap last READ GetLast NOTIFY changed)
        /** How many actions were emitted since start. */
        Q_PROPERTY(int delivered READ GetDelivered NOTIFY changed)

    public:
        /** Most actions kept while the shell isn't ready. */
        static constexpr int MaxPending = 4;

        static LinkInbox* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);
        /** @brief The process-wide instance (QML's singleton is this one). Create it on the GUI thread first. */
        static LinkInbox& Instance();

        /**
         * @brief Thread-safe entry for the platform (Android's JNI). Queued to the GUI thread.
         * @param Source "view" or "share" (anything else is refused).
         * @param Text The intent's data URI or EXTRA_TEXT, untrusted.
         */
        static void Post(const QString& Source, const QString& Text);

        /**
         * @brief Decides and delivers an action (GUI thread). QML may call it too: the desktop
         *        preview and the tests stand in for the system with it.
         */
        Q_INVOKABLE void deliver(const QString& Source, const QString& Text);
        /** @brief The shell is up: pending actions are emitted now, in order, and new ones at once. */
        Q_INVOKABLE void ready();
        /** @brief Tests: forget pending actions and go back to "not ready". */
        Q_INVOKABLE void reset();

        int GetPending() const { return static_cast<int>(Pending.size()); }
        bool IsReady() const { return bReady; }
        QVariantMap GetLast() const { return Last; }
        int GetDelivered() const { return Delivered; }

    signals:
        void changed();
        /**
         * An action for the shell.
         * @param action `{kind: "route"|"play"|"jam"|"search"|"refused", ...}` (LinkIntake).
         */
        void linkAction(const QVariantMap& action);

    private:
        explicit LinkInbox(QObject* Parent = nullptr);
        void Emit(const QVariantMap& Action);

        QList<QVariantMap> Pending;
        QVariantMap Last;
        int Delivered = 0;
        bool bReady = false;
    };
} // namespace unsignedhx
