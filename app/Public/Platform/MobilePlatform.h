#pragma once
#include <memory>

#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Design/DynamicColourTheme.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    /**
     * @brief The native calls behind MobilePlatform (ADR-0281). One implementation per platform:
     *        `Private/Platform/Desktop/MobilePlatformDesktop.cpp` does nothing;
     *        `Private/Platform/Android/MobilePlatformAndroid.cpp` calls the Kotlin `AndroidUi`
     *        singleton over JNI (ROADMAP 14.2.6, ADR-0325).
     */
    class IMobilePlatformBackend {
    public:
        virtual ~IMobilePlatformBackend() = default;
        /**
         * @brief `View.performHapticFeedback(Constant)` on the activity's root view.
         * @param Constant A `HapticFeedbackConstants` value from MobilePlatform::HapticConstant.
         */
        virtual void PerformHaptic(int Constant) = 0;
        /** @brief `Activity.moveTaskToBack(true)`: leaving the app keeps playback (MOBILE_UX.md "Back"). */
        virtual void MoveTaskToBack() = 0;
        /**
         * @brief Opens the system file picker (`ACTION_OPEN_DOCUMENT`, ADR-0318). The answer comes
         *        later through MobilePlatform::DeliverPickedFile on the GUI thread: a copy of the
         *        picked document (at most `MaxBytes`) in the app's cache as a file URL, or an empty
         *        URL when the user cancelled. The document's content URI never reaches QML.
         * @param MimeTypes The types to offer ("application/json").
         * @param MaxBytes Larger documents are refused (delivered as an empty URL).
         * @return False when this platform has no native picker (the desktop): QML uses its own dialog.
         */
        virtual bool PickFile(const QStringList& MimeTypes, qint64 MaxBytes) = 0;
        /**
         * @brief SHA-256 of the APK's signing certificate as upper-case hex pairs separated by
         *        colons (PackageManager `GET_SIGNING_CERTIFICATES`), shown in About (ADR-0261).
         * @return Empty off Android.
         */
        virtual QString SigningCertificateSha256() const = 0;
        /** @brief `FLAG_KEEP_SCREEN_ON` on the activity's window (the lyrics screen while playing). */
        virtual void SetKeepScreenOn(bool bOn) = 0;
        /**
         * @brief `filterTouchesWhenObscured` on Qt's views: touches that pass through another
         *        app's overlay are dropped while a sensitive sheet is open (tapjacking).
         */
        virtual void SetObscuredTouchFilter(bool bOn) = 0;
        /**
         * @brief The system share sheet (`Intent.createChooser(ACTION_SEND)`).
         * @param Text The text (a link) to share; may be empty when a file is shared.
         * @param Subject EXTRA_SUBJECT (optional).
         * @param FilePath A local file to share through the FileProvider, or empty. The Android
         *        side copies it into `cacheDir/share/` first (only that folder is shared) and
         *        grants the chosen app read access for this one intent.
         * @param MimeType The file's type ("image/png"); "text/plain" for text.
         * @return False when there is no share sheet (the desktop) or it couldn't open.
         */
        virtual bool Share(const QString& Text, const QString& Subject, const QString& FilePath, const QString& MimeType) = 0;
        /**
         * @brief Opens one of the system's settings pages for this app.
         * @param Page "battery" (battery optimisation), "notifications" or "app" (app info).
         * @return False when there is no such page here (the desktop).
         */
        virtual bool OpenSystemSettings(const QString& Page) = 0;
        /** @brief Asks for POST_NOTIFICATIONS (API 33+; the settings page when already refused). @return False off Android. */
        virtual bool RequestNotifications() = 0;
        /**
         * @brief Writes the redacted diagnostic bundle on a worker thread and opens the share sheet
         *        with it (Diagnostics.shareBundle, 14.2.5, ADR-0323).
         * @return False where there is no bundle to share this way (the desktop has its own menu item).
         */
        virtual bool ShareDiagnosticBundle() = 0;
        /** @brief The crash and exit reports' file names in files/crash, newest first; empty off Android. */
        virtual QStringList CrashReports() const = 0;
    };

    /** @brief The backend for this build's platform (defined in the platform's implementation file). */
    std::unique_ptr<IMobilePlatformBackend> CreateMobilePlatformBackend();

    /**
     * @brief What the phone UI needs from the system, as QML properties (ADR-0281): window insets,
     *        font and animation scales, TalkBack, dynamic colour, haptics and leaving the app.
     *
     * The phone shell (app/qml/mobile) reads only this object, never Android APIs, so it runs on
     * the desktop today: there every value is the neutral default (no insets, scale 1, no
     * TalkBack, no dynamic colour) and haptics are recorded but not felt. On Android the JNI layer
     * calls UpdateSystemState() whenever the system changes (insets on every layout pass, the
     * font scale and dark mode on a configuration change, the animator scale and TalkBack from
     * their observers).
     *
     * Side effects of a state change: the animator scale reaches Theme::SetSystemMotionScale
     * (reduced motion), and a dynamic palette on API 31+ becomes the "System colours" theme
     * through ThemeManager::SetSystemColours (hidden on Android 11, ADR-0260).
     *
     * `simulate()` lets the desktop preview (`ytm-mobile-preview`) and the QML tests stand in for
     * the system. It is refused on Android, where the system is the only source.
     *
     * Threading: GUI thread only (the JNI layer posts to it).
     */
    class MobilePlatform : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON
        /** Built for Android (false on the desktop, also in the preview). */
        Q_PROPERTY(bool android READ IsAndroid CONSTANT)
        /** Android API level (30 = Android 11); 0 off Android unless simulated. */
        Q_PROPERTY(int apiLevel READ GetApiLevel NOTIFY changed)
        /** System bar and cutout insets in dp, for edge-to-edge layout (status bar, gesture/nav bar, cutouts). */
        Q_PROPERTY(qreal insetTop READ GetInsetTop NOTIFY changed)
        Q_PROPERTY(qreal insetBottom READ GetInsetBottom NOTIFY changed)
        Q_PROPERTY(qreal insetLeft READ GetInsetLeft NOTIFY changed)
        Q_PROPERTY(qreal insetRight READ GetInsetRight NOTIFY changed)
        /** The user's font scale (Android 14 goes to 2.0); text sizes follow it non-linearly (MTokens). */
        Q_PROPERTY(qreal fontScale READ GetFontScale NOTIFY changed)
        /** ANIMATOR_DURATION_SCALE: 0 = "Remove animations" (also pushed into Theme). */
        Q_PROPERTY(qreal animatorScale READ GetAnimatorScale NOTIFY changed)
        /** TalkBack (or another spoken-feedback service) is on: haptics are left to it. */
        Q_PROPERTY(bool screenReaderActive READ IsScreenReaderActive NOTIFY changed)
        /** The system is in dark mode (picks the System colours scheme). */
        Q_PROPERTY(bool darkMode READ IsDarkMode NOTIFY changed)
        /** The "System colours" theme is offered (API 31+ with a palette that passes the contrast check). */
        Q_PROPERTY(bool dynamicColourAvailable READ IsDynamicColourAvailable NOTIFY changed)
        /** Settings > Accessibility > Haptic feedback (on by default). */
        Q_PROPERTY(bool hapticsEnabled READ IsHapticsEnabled WRITE SetHapticsEnabled NOTIFY changed)
        /** The last haptic kind performed (tests and the preview's log); empty before any. */
        Q_PROPERTY(QString lastHaptic READ GetLastHaptic NOTIFY hapticPerformed)
        /** How many haptics were performed (tests). */
        Q_PROPERTY(int hapticCount READ GetHapticCount NOTIFY hapticPerformed)
        /** The SHA-256 of the app's signing certificate ("AB:CD:..."), empty when unknown (desktop, unsigned build). */
        Q_PROPERTY(QString signingCertificateSha256 READ GetSigningCertificateSha256 NOTIFY changed)
        /** A pickFile() is waiting for its answer. */
        Q_PROPERTY(bool pickingFile READ IsPickingFile NOTIFY pickingFileChanged)
        /** Some screen asked to keep the display on (keepScreenOnFor). */
        Q_PROPERTY(bool keepScreenOn READ IsKeepScreenOn NOTIFY windowFlagsChanged)
        /** Touches through other apps' overlays are filtered (filterObscuredTouchesFor). */
        Q_PROPERTY(bool obscuredTouchFilter READ IsObscuredTouchFilter NOTIFY windowFlagsChanged)
        /** The system may restrict us in the background (battery optimisation on: the first-run tip). */
        Q_PROPERTY(bool batteryOptimized READ IsBatteryOptimized NOTIFY changed)
        /** The app may post notifications (download progress; API 33+ asks). */
        Q_PROPERTY(bool notificationsAllowed READ IsNotificationsAllowed NOTIFY changed)
        /** The last share asked for: { kind: "text"|"file", text, file, mimeType, shown } (tests and the preview). */
        Q_PROPERTY(QVariantMap lastShare READ GetLastShare NOTIFY shared)

    public:
        /** @brief The system's state as the platform reports it. */
        struct SystemState {
            /** Android API level; 0 off Android. */
            int ApiLevel = 0;
            /** Insets in dp. */
            qreal InsetTop = 0;
            qreal InsetBottom = 0;
            qreal InsetLeft = 0;
            qreal InsetRight = 0;
            /** Configuration.fontScale. */
            qreal FontScale = 1.0;
            /** Settings.Global.ANIMATOR_DURATION_SCALE. */
            qreal AnimatorScale = 1.0;
            /** AccessibilityManager.isTouchExplorationEnabled(). */
            bool bScreenReader = false;
            /** Configuration.uiMode night. */
            bool bDarkMode = true;
            /** The system_accent/neutral palettes (empty below API 31). */
            DynamicColourTheme::Palette Palette;
            /** PowerManager: not on the "ignore battery optimisations" list. */
            bool bBatteryOptimized = false;
            /** NotificationManager.areNotificationsEnabled(). */
            bool bNotificationsAllowed = true;
        };

        /** @brief A step of the system's predictive back gesture (Android 14+). */
        enum class BackPhase { Started, Progressed, Cancelled };

        static MobilePlatform* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);
        /** @brief The process-wide instance (QML's singleton is this one). */
        static MobilePlatform& Instance();

        /**
         * @brief The HapticFeedbackConstants value for one of our haptic kinds (MOBILE_UX.md "Haptics").
         * @param Kind confirm, longPress, virtualKey (tab switches, skip buttons), gestureStart, gestureEnd, segmentTick, toggleOn, toggleOff, reject.
         * @param ApiLevel The device's API level: newer constants fall back on older systems.
         * @return The constant, or -1 for an unknown kind or "no haptic on this level".
         */
        static int HapticConstant(const QString& Kind, int ApiLevel);

        /** @brief New system state from the platform (Android's JNI layer). */
        void UpdateSystemState(const SystemState& State);
        /** @brief The current state. */
        const SystemState& GetSystemState() const { return State; }

        /**
         * @brief Performs a haptic for a user action (never for passive events).
         * @param Kind See HapticConstant.
         * @return True if one was performed: false when haptics are off, TalkBack is on, or the kind is unknown.
         */
        Q_INVOKABLE bool haptic(const QString& Kind);
        /** @brief Leaves the app without stopping it (the last Back on the Home tab). */
        Q_INVOKABLE void moveTaskToBack();
        /**
         * @brief Opens the system file picker (theme import, ADR-0318). filePicked(purpose, url)
         *        follows with a local file URL, or an empty URL when cancelled.
         * @param Purpose Handed back with the answer, so several pages can share the picker ("theme").
         * @param MimeTypes Types to offer.
         * @return False when there is no native picker (the desktop, unless simulated): use FileDialog.
         */
        Q_INVOKABLE bool pickFile(const QString& Purpose, const QStringList& MimeTypes);
        /** @brief The backend's answer to pickFile (GUI thread). @param File Local file URL, or empty (cancelled). */
        void DeliverPickedFile(const QUrl& File);
        /** @brief The largest document pickFile hands over (theme files are capped at 64 KB, ThemeManager). */
        static constexpr qint64 MaxPickedBytes = 64 * 1024;
        /**
         * @brief The system's predictive back gesture (the JNI layer, GUI thread): emits
         *        backGestureStarted / backGestureProgressed / backGestureCancelled. A commit arrives
         *        as the Back key, as on Android 13 and older.
         */
        void DeliverBackGesture(BackPhase Phase, qreal Progress, bool bFromLeftEdge);

        /**
         * @brief Keeps the screen on while any reason holds (FLAG_KEEP_SCREEN_ON).
         * @param Reason Who asks ("lyrics"); each reason is switched on and off on its own.
         * @param bOn Hold or release.
         */
        Q_INVOKABLE void keepScreenOnFor(const QString& Reason, bool bOn);
        /**
         * @brief Filters touches that pass through another app's overlay while any reason holds
         *        (sign-in, pairing confirmation, sign out, delete downloads; PLATFORM_ANDROID.md "Tapjacking").
         */
        Q_INVOKABLE void filterObscuredTouchesFor(const QString& Reason, bool bOn);
        /**
         * @brief Opens the system share sheet with a text (a link).
         * @return False where there is no share sheet (the desktop): copy to the clipboard instead.
         */
        Q_INVOKABLE bool shareText(const QString& Text, const QString& Subject = QString());
        /**
         * @brief Shares a local file (a share card) through the FileProvider.
         * @param File A local file URL of an existing file; anything else is refused (lastShare unchanged).
         * @param MimeType "image/png" and the like; types outside image/ and text/ are refused.
         * @return False where there is no share sheet or the file was refused.
         */
        Q_INVOKABLE bool shareFile(const QUrl& File, const QString& MimeType, const QString& Subject = QString());
        /** @brief Opens a system settings page: "battery", "notifications" or "app". @return False off Android. */
        Q_INVOKABLE bool openSystemSettings(const QString& Page);
        /** @brief Asks for the notification permission (API 33+), else opens the settings page. */
        Q_INVOKABLE bool requestNotifications();
        /** @brief Settings > About's "Share diagnostic bundle" (ADR-0323). @return False off Android. */
        Q_INVOKABLE bool shareDiagnosticBundle();
        /** @brief The crash reports kept on the phone (file names, newest first); read when About opens. */
        Q_INVOKABLE QStringList crashReports() const;
        /**
         * @brief Desktop preview and tests: overrides parts of the system state. Keys: insetTop,
         *        insetBottom, insetLeft, insetRight, fontScale, animatorScale, screenReader,
         *        apiLevel, darkMode, seed (a #RRGGBB colour → an approximate palette; "" clears it),
         *        signingCertificate (text for About), pickedFile (the next pickFile() answers with
         *        this file URL; "" answers "cancelled"), batteryOptimized, notificationsAllowed,
         *        reset (true → back to the defaults first; also releases keep-screen-on and the
         *        overlay filter, and forgets lastShare).
         * @param Values The keys to change; others keep their value.
         * @return False on Android (the system is the only source there).
         */
        Q_INVOKABLE bool simulate(const QVariantMap& Values);

        bool IsAndroid() const;
        int GetApiLevel() const { return State.ApiLevel; }
        qreal GetInsetTop() const { return State.InsetTop; }
        qreal GetInsetBottom() const { return State.InsetBottom; }
        qreal GetInsetLeft() const { return State.InsetLeft; }
        qreal GetInsetRight() const { return State.InsetRight; }
        qreal GetFontScale() const { return State.FontScale; }
        qreal GetAnimatorScale() const { return State.AnimatorScale; }
        bool IsScreenReaderActive() const { return State.bScreenReader; }
        bool IsDarkMode() const { return State.bDarkMode; }
        bool IsDynamicColourAvailable() const { return bDynamicColour; }
        bool IsHapticsEnabled() const { return bHapticsEnabled; }
        void SetHapticsEnabled(bool bEnabled);
        QString GetLastHaptic() const { return LastHaptic; }
        QString GetSigningCertificateSha256() const;
        bool IsPickingFile() const { return !PickPurpose.isEmpty(); }
        int GetHapticCount() const { return HapticCount; }
        bool IsKeepScreenOn() const { return !KeepScreenOnReasons.isEmpty(); }
        bool IsObscuredTouchFilter() const { return !ObscuredFilterReasons.isEmpty(); }
        bool IsBatteryOptimized() const { return State.bBatteryOptimized; }
        bool IsNotificationsAllowed() const { return State.bNotificationsAllowed; }
        QVariantMap GetLastShare() const { return LastShare; }

    signals:
        void changed();
        /** A haptic was performed (kind as passed to haptic()). */
        void hapticPerformed(const QString& Kind);
        /** moveTaskToBack() ran (the desktop preview shows it; tests check it). */
        void taskMovedToBack();
        /**
         * Predictive back (Android 14+'s OnBackAnimationCallback; ADR-0284): a back swipe started
         * from the left (true) or right edge. Progress follows, then either the Back key arrives
         * (commit, through the shell's Back shortcut) or backGestureCancelled(). Android 13 and
         * older send only the Back key. The preview and tests emit these themselves.
         */
        void backGestureStarted(bool fromLeftEdge);
        /** The swipe's progress, 0 to 1 (already eased by the system). */
        void backGestureProgressed(qreal progress);
        /** The user let go without committing: the preview animates back. */
        void backGestureCancelled();
        /**
         * The answer to pickFile().
         * @param purpose As passed to pickFile.
         * @param file A local file URL, or an empty URL when the user cancelled.
         */
        void filePicked(const QString& purpose, const QUrl& file);
        /** pickingFile changed. */
        void pickingFileChanged();
        /** keepScreenOn or obscuredTouchFilter changed. */
        void windowFlagsChanged();
        /** shareText/shareFile accepted a share (lastShare holds what and whether a sheet opened). */
        void shared();

    private:
        explicit MobilePlatform(QObject* Parent = nullptr);

        std::unique_ptr<IMobilePlatformBackend> Backend;
        SystemState State;
        bool bDynamicColour = false;
        bool bHapticsEnabled = true;
        QString LastHaptic;
        int HapticCount = 0;
        /** The waiting pickFile's purpose; empty when none waits. */
        QString PickPurpose;
        /** simulate(): the certificate text About shows (desktop preview and tests). */
        QString SimulatedCertificate;
        /** simulate(): the next pickFile answers with this (a file URL, or "" = cancelled). */
        bool bSimulatedPick = false;
        QString SimulatedPick;
        /** Who holds the screen on / the overlay filter. */
        QSet<QString> KeepScreenOnReasons;
        QSet<QString> ObscuredFilterReasons;
        QVariantMap LastShare;
        /** Adds or removes Reason; true when the set went from empty to not or back. */
        static bool Toggle(QSet<QString>& Reasons, const QString& Reason, bool bOn);
    };
} // namespace unsignedhx
