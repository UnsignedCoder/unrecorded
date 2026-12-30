#pragma once
#include <memory>

#include <QObject>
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
     *        `Private/Platform/Desktop/MobilePlatformDesktop.cpp` does nothing; the Android one
     *        (JNI `AndroidUi`, ADR-0252) is added with the toolchain (ROADMAP 14.3, 14.5.0).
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
        };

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
         * @brief Desktop preview and tests: overrides parts of the system state. Keys: insetTop,
         *        insetBottom, insetLeft, insetRight, fontScale, animatorScale, screenReader,
         *        apiLevel, darkMode, seed (a #RRGGBB colour → an approximate palette; "" clears it),
         *        signingCertificate (text for About), pickedFile (the next pickFile() answers with
         *        this file URL; "" answers "cancelled"), reset (true → back to the defaults first).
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
    };
} // namespace unsignedhx
