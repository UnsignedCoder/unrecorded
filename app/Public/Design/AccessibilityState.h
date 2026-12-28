#pragma once
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QQuickItem> // complete type: moc registers it for the Q_INVOKABLEs
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {

    /**
     * @brief Keyboard and system accessibility state for every QML component (plan 9.8,
     *        ADR-0057), as the QML singleton `A11y`.
     *
     * - `keyboardNavigation`: true after a navigation key (Tab, arrows, Home/End, Page Up/Down, F6),
     *   false after a mouse or touch press. FocusRing draws only while it's true, so a click
     *   never leaves a ring behind but Tab always shows where focus is (the CSS
     *   `:focus-visible` rule).
     * - `reducedMotion` / `highContrast`: the Windows settings, read at start and again on
     *   WM_SETTINGCHANGE / WM_SYSCOLORCHANGE / WM_THEMECHANGED. They are pushed into Theme, so every
     *   `Theme.motion.*` becomes 0 and every colour token becomes a system colour without any
     *   component having to know.
     * - `handlesSpace(item)` and `ensureVisible(item)`: helpers for the shell (the global
     *   Space shortcut must not steal Space from a focused button or field; keyboard focus that
     *   lands off-screen scrolls into view in every enclosing Flickable).
     *
     * @note GUI thread only. The event filter looks only at the event type and key.
     */
    class AccessibilityState : public QObject, public QAbstractNativeEventFilter {
        Q_OBJECT
        QML_NAMED_ELEMENT(A11y)
        QML_SINGLETON
        /** The last input was a navigation key (focus rings visible). */
        Q_PROPERTY(bool keyboardNavigation READ IsKeyboardNavigation NOTIFY keyboardNavigationChanged)
        /** Windows "Animation effects" is off. */
        Q_PROPERTY(bool reducedMotion READ IsReducedMotion NOTIFY systemChanged)
        /** A Windows contrast theme is on. */
        Q_PROPERTY(bool highContrast READ IsHighContrast NOTIFY systemChanged)

    public:
        /** QML singleton factory: the shared Instance(). */
        static AccessibilityState* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);
        /** @brief The process-wide instance (installs its filters on first use). */
        static AccessibilityState& Instance();

        bool IsKeyboardNavigation() const { return bKeyboardNavigation; }
        bool IsReducedMotion() const { return bReducedMotion; }
        bool IsHighContrast() const { return bHighContrast; }

        /** @brief Sets keyboardNavigation directly (tests). */
        Q_INVOKABLE void setKeyboardNavigation(bool bValue);
        /** @brief Re-reads the system settings and applies them to Theme. */
        Q_INVOKABLE void refreshSystemSettings();

        /**
         * @brief True if Item uses Space itself: buttons, switches, check boxes, text fields,
         *        sliders and combo boxes. The shell's play/pause Space shortcut is disabled then.
         */
        Q_INVOKABLE static bool handlesSpace(QQuickItem* Item);

        /**
         * @brief Scrolls every Flickable around Item (ListView, GridView, page Flickables) just
         *        enough to show Item with a small margin. No-op for items already visible.
         */
        Q_INVOKABLE static void ensureVisible(QQuickItem* Item);

    signals:
        void keyboardNavigationChanged();
        void systemChanged();

    protected:
        bool eventFilter(QObject* Watched, QEvent* Event) override;
        bool nativeEventFilter(const QByteArray& EventType, void* Message, qintptr* Result) override;

    private:
        AccessibilityState();

        bool bKeyboardNavigation = false;
        bool bReducedMotion = false;
        bool bHighContrast = false;
    };

} // namespace unsignedhx
