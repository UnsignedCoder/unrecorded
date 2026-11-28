#pragma once
#include <memory>

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQuickWindow>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Platform/LaunchArguments.h"
#include "app/Public/Platform/LinkRouter.h"
#include "app/Public/Platform/MediaSessionState.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class PlayerBridge;
    class SettingsBridge;

    /**
     * @brief Windows integration for the app (Phase 9.1 to 9.6), as the QML singleton `Desktop`.
     *
     * One coordinator, many small Win32/WinRT pieces under `app/Public|Private/Platform/Win`:
     * - **SMTC** (SmtcSession): overlay, lock screen and media keys; metadata, artwork from the
     *   thumbnail cache, buttons and the seek timeline.
     * - **Global hotkeys** (GlobalHotkeys): `hotkeys.*` settings, off by default; status per
     *   action for the settings page ("active", "conflict", "invalid", "off").
     * - **Tray** (TrayIcon): show/hide, play/pause, next, previous, quit; tooltip = current
     *   track; close-to-tray (`windows.close_to_tray`); track-change notifications
     *   (`windows.track_toasts`).
     * - **Taskbar** (TaskbarButton): thumbnail toolbar and progress on the button.
     * - **Links** (LinkRouter, SingleInstance): pasted links, `--url` from a second launch or the
     *   `unrecorded://` protocol (`windows.link_protocol`), Jam links (open the Jam page, prefilled).
     * - **Extras**: autostart (`windows.autostart`), keep the PC awake only while audio plays
     *   (`windows.prevent_sleep`), Discord Rich Presence (`discord.enabled` + `discord.client_id`).
     *
     * Everything native starts in Attach(), which main() calls once Main.qml exists, so QML
     * tests that create the singleton get a passive object. State comes from PlayerBridge's
     * signals; settings from AppSettings' `changed` signal (re-read and diffed).
     *
     * @note GUI thread only. Callbacks from SMTC, the pipe listener and Discord's worker are
     *       posted to the GUI thread.
     * @see docs/PLATFORM_WINDOWS.md, ADR-0047 … ADR-0051
     */
    class WindowsIntegration : public QObject, public QAbstractNativeEventFilter {
        Q_OBJECT
        QML_NAMED_ELEMENT(Desktop)
        QML_SINGLETON

        /** Bumped whenever a status below changes (bindings that call hotkeyStatus() read it). */
        Q_PROPERTY(int revision READ GetRevision NOTIFY statusChanged)
        /** The unrecorded:// protocol is registered for some executable (HKCU). */
        Q_PROPERTY(bool protocolRegistered READ IsProtocolRegistered NOTIFY statusChanged)
        /** It is registered for a different executable than this one (another copy of the app). */
        Q_PROPERTY(bool protocolElsewhere READ IsProtocolElsewhere NOTIFY statusChanged)
        /** The Run value exists. */
        Q_PROPERTY(bool autostartRegistered READ IsAutostartRegistered NOTIFY statusChanged)
        /** "off", "needsClientId", "notRunning", "connected". */
        Q_PROPERTY(QString discordStatus READ GetDiscordStatus NOTIFY statusChanged)
        /** Started by autostart with close-to-tray on: the main window starts hidden. */
        Q_PROPERTY(bool startHidden READ IsStartHidden CONSTANT)
        /** Started by autostart with close-to-tray off: the main window starts minimised. */
        Q_PROPERTY(bool startMinimized READ IsStartMinimized CONSTANT)

    public:
        /** The global-shortcut actions, in settings-page order (keys are `hotkeys.<action>`). */
        static const QStringList& HotkeyActions();

        /**
         * @param InPlayer The player (may be null: tests).
         * @param InSettings The settings bridge (may be null: tests).
         */
        WindowsIntegration(PlayerBridge* InPlayer, SettingsBridge* InSettings, QObject* Parent = nullptr);
        ~WindowsIntegration() override;

        /** QML singleton factory: PlayerBridge and AppSettings come from the same QML engine. */
        static WindowsIntegration* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /** @brief The validated command line of this launch (main(), before QML loads). */
        static void SetLaunchArguments(const LaunchArguments& Args);

        /**
         * @brief Starts every native piece for the main window and handles the launch link.
         * @param Window The app's main window.
         */
        void Attach(QQuickWindow* Window);

        /**
         * @brief A message from a second launch (any thread is fine: it is posted to the GUI
         *        thread). Re-validated, then the window comes to the front and the link opens.
         */
        void ReceiveForwarded(const QByteArray& Payload);

        /** @brief Encodes arguments for SingleInstance::Forward (a JSON array of strings). */
        static QByteArray EncodeForward(const LaunchArguments& Args);
        /** @brief Decodes and re-validates a forwarded message (untrusted). */
        static Result<LaunchArguments> DecodeForward(const QByteArray& Payload);

        int GetRevision() const { return Revision; }
        bool IsProtocolRegistered() const { return bProtocolRegistered; }
        bool IsProtocolElsewhere() const { return bProtocolElsewhere; }
        bool IsAutostartRegistered() const { return bAutostartRegistered; }
        QString GetDiscordStatus() const { return DiscordStatus; }
        bool IsStartHidden() const { return bStartHidden; }
        bool IsStartMinimized() const { return bStartMinimized; }

        /**
         * @brief Opens a pasted or forwarded link: a page (openRoute), playback, or the Jam note.
         * @return False if Text isn't a link at all (the search box then searches); true if it was
         *         one, including a refused one (a toast explains).
         */
        Q_INVOKABLE bool openLink(const QString& Text);
        /** @brief "off", "active", "conflict" or "invalid" for a hotkey action. */
        Q_INVOKABLE QString hotkeyStatus(const QString& Action) const;
        /** @brief The actions (for a Repeater). */
        Q_INVOKABLE QStringList hotkeyActions() const { return HotkeyActions(); }
        /** @brief {chord, error} from a key press on the settings page (chord "" on error). */
        Q_INVOKABLE QVariantMap chordFromKey(int Key, int Modifiers) const;
        /** @brief Deletes the protocol registration, whoever made it (Settings > "Remove"). */
        Q_INVOKABLE void unregisterProtocol();
        /** @brief Shows and focuses the main window (restoring it from the tray or minimised). */
        Q_INVOKABLE void showWindow();
        /**
         * @brief A tray notification that something waits in the window (an AI consent or pairing
         *        request, 13.5). It carries no action: clicking the tray icon only brings the
         *        window up, where the dialog is. A notification never approves anything.
         */
        Q_INVOKABLE void showNotice(const QString& Title, const QString& Text);
        /** @brief Hides to the tray when visible and focused, else shows. */
        Q_INVOKABLE void toggleWindow();
        /** @brief Quits the app (the tray's Quit; bypasses close-to-tray). */
        Q_INVOKABLE void quit();
        /**
         * @brief The shell's router listens now (AppShell, once complete): routes and toasts
         *        raised before it existed (the launch link, a second launch's link, ADR-0210)
         *        are emitted now, in order. Later ones are emitted at once.
         */
        Q_INVOKABLE void routesReady();
        /** @brief routesReady() ran. */
        bool AreRoutesReady() const { return bRoutesReady; }

        bool nativeEventFilter(const QByteArray& EventType, void* Message, qintptr* Result) override;

    signals:
        void statusChanged();
        /** Open a page: Router.go(page, props). */
        void openRoute(const QString& page, const QVariantMap& props);
        /** A message for the toast area. */
        void toast(const QString& message);

    protected:
        bool eventFilter(QObject* Watched, QEvent* Event) override;

    private:
        /** Native pieces (pimpl: no windows.h here). */
        struct Native;

        /** Re-reads the Windows settings and applies what changed. */
        void ApplySettings();
        /** Registers the hotkeys from settings and updates their statuses. */
        void ApplyHotkeys();
        /** Brings the protocol and Run registrations in line with the settings. */
        void ApplyRegistrations(bool bFromUserChange);
        /** Re-reads the registry state for the settings page. */
        void RefreshRegistrationState();
        /** Player state changed: SMTC, taskbar, tray, power, Discord. */
        void OnPlayerChanged();
        /** New track: metadata, artwork fetch, toast. */
        void OnTrackChanged();
        /** Position tick (throttled pushes). */
        void OnPositionChanged();
        /** Pushes the Discord activity for the current state. */
        void PushDiscord();
        /** Fetches the artwork bytes for the current track (engine thumbnail cache), then hands them to SMTC. */
        void FetchArtwork(const QString& Url, const QString& VideoId);
        /** Runs a parsed link. */
        void Route(const LinkTarget& Target);
        /** A hotkey or tray command. */
        void RunAction(const QString& Action);
        /** Builds the native icons (SVGs rasterised once). */
        void BuildIcons();
        /** Reads a settings value (or Default without a settings bridge). */
        QVariant Setting(const char* Key, const QVariant& Default) const;
        /** Bumps Revision and emits statusChanged. */
        void BumpStatus();

        /** The player. */
        QPointer<PlayerBridge> Player;
        /** The settings. */
        QPointer<SettingsBridge> SettingsRef;
        /** The main window. */
        QPointer<QQuickWindow> Window;
        /** Native objects. */
        std::unique_ptr<Native> Win;
        /** Last mapped player state. */
        MediaSessionState Last;
        /** Per-action hotkey status. */
        QHash<QString, QString> HotkeyStatus;
        /** Last applied Windows settings (to diff). */
        QVariantMap Applied;
        /** When the timeline was last pushed (ms since epoch) and where it was. */
        qint64 LastTimelinePush = 0;
        /** Position at the last push (detects seeks). */
        qint64 LastPushedPosition = 0;
        /** Status counter. */
        int Revision = 0;
        /** The protocol is registered (any exe). */
        bool bProtocolRegistered = false;
        /** Registered for another exe. */
        bool bProtocolElsewhere = false;
        /** The Run value exists. */
        bool bAutostartRegistered = false;
        /** Discord status name. */
        QString DiscordStatus = QStringLiteral("off");
        /** Quitting: close events are let through. */
        bool bQuitting = false;
        /** We currently hold ES_SYSTEM_REQUIRED. */
        bool bHoldingAwake = false;
        /** The "still running in the tray" note was shown this session. */
        bool bTrayNoteShown = false;
        /** Start hidden in the tray (autostart + close-to-tray). */
        bool bStartHidden = false;
        /** Start minimised (autostart without close-to-tray). */
        bool bStartMinimized = false;
        /** Attach() ran. */
        bool bAttached = false;
        /** The shell listens for openRoute and toast (routesReady). */
        bool bRoutesReady = false;
        /** Routes and toasts raised before the shell listened: {page, props} or {"", {message}}. */
        QList<QPair<QString, QVariantMap>> PendingRoutes;
        /** Emits openRoute now, or keeps it until routesReady(). */
        void EmitRoute(const QString& Page, const QVariantMap& Props);
        /** Emits toast now, or keeps it until routesReady(). */
        void EmitToast(const QString& Message);
        /** The launch arguments (SetLaunchArguments). */
        static inline LaunchArguments Launch;
    };
} // namespace unsignedhx
