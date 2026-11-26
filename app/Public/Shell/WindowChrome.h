#pragma once
#include <QAbstractNativeEventFilter>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtQml/qqmlregistration.h>

namespace unsignedhx {
    /**
     * @brief Custom title bar for a frameless window that still behaves like a native one on
     *        Windows (plan 6.5.1): resize borders, Aero Snap, shadow, minimise/maximise
     *        animations, and the Windows 11 Snap Layouts flyout on the maximise button.
     *
     * How: the window is frameless to Qt, but keeps WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX
     * for Windows. WM_NCCALCSIZE removes the system title bar, and WM_NCHITTEST answers:
     * - edges → resize (HTLEFT, HTTOPRIGHT, ...) when not maximised
     * - `maximizeButton` → HTMAXBUTTON (this is what shows Snap Layouts on hover), with the
     *   click and hover state handled here, since non-client clicks never reach QML
     * - inside the title bar but not over an `interactiveItems` item → HTCAPTION (drag,
     *   double-click maximise, system menu)
     * - anything else → HTCLIENT (normal QML input)
     *
     * QML:
     * ```
     * WindowChrome { window: root; titleBar: titleBar; maximizeButton: maxBtn; interactiveItems: [backBtn, search] }
     * ```
     * @note Windows only; elsewhere it does nothing, and the window keeps its normal frame.
     */
    class WindowChrome : public QObject, public QAbstractNativeEventFilter {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QQuickWindow* window READ GetWindow WRITE SetWindow NOTIFY windowChanged)
        /** The draggable title bar area (its height defines the caption band). */
        Q_PROPERTY(QQuickItem* titleBar MEMBER TitleBar NOTIFY itemsChanged)
        /** The maximise button: hit-tested as HTMAXBUTTON for Snap Layouts. */
        Q_PROPERTY(QQuickItem* maximizeButton MEMBER MaximizeButton NOTIFY itemsChanged)
        /** Title-bar items that take clicks themselves (buttons, search box). */
        Q_PROPERTY(QList<QQuickItem*> interactiveItems MEMBER InteractiveItems NOTIFY itemsChanged)
        /** Hover/press state of the maximise button (it can't see the mouse itself). */
        Q_PROPERTY(bool maximizeHovered READ IsMaximizeHovered NOTIFY maximizeStateChanged)
        Q_PROPERTY(bool maximizePressed READ IsMaximizePressed NOTIFY maximizeStateChanged)
        /** The window is maximised (icon swap: maximise vs restore). */
        Q_PROPERTY(bool maximized READ IsWindowMaximized NOTIFY maximizedChanged)

    public:
        explicit WindowChrome(QObject* Parent = nullptr);
        ~WindowChrome() override;

        QQuickWindow* GetWindow() const { return Window; }
        void SetWindow(QQuickWindow* Value);
        bool IsMaximizeHovered() const { return bMaximizeHovered; }
        bool IsMaximizePressed() const { return bMaximizePressed; }
        bool IsWindowMaximized() const;

        Q_INVOKABLE void minimize();
        Q_INVOKABLE void toggleMaximize();
        Q_INVOKABLE void close();

        bool nativeEventFilter(const QByteArray& EventType, void* Message, qintptr* Result) override;

        /** @brief Hit-test result codes, platform-neutral (tests). */
        enum class Hit { Client, Caption, MaxButton, Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight };
        Q_ENUM(Hit)
        /** @brief HitTest for QML tests: returns the Hit value as an int. */
        Q_INVOKABLE int hitTestAt(qreal X, qreal Y, bool bMaximised) const { return static_cast<int>(HitTest(QPointF(X, Y), bMaximised)); }
        /**
         * @brief The hit test in logical (QML) pixels. Pure apart from reading item geometry.
         * @param Point Position in window coordinates.
         * @param bMaximised No resize borders when maximised.
         */
        Hit HitTest(QPointF Point, bool bMaximised) const;

    signals:
        void windowChanged();
        void itemsChanged();
        void maximizeStateChanged();
        void maximizedChanged();

    private:
        void Install();
        bool ItemContains(QQuickItem* Item, QPointF ScenePoint) const;
        void SetMaximizeState(bool bHovered, bool bPressed);

        QPointer<QQuickWindow> Window;
        /** Native handle captured once at install. The filter must never call winId(): after
         *  Qt destroys the platform window, winId() would create a new one mid-teardown. */
        quintptr NativeHandle = 0;
        QPointer<QQuickItem> TitleBar;
        QPointer<QQuickItem> MaximizeButton;
        QList<QQuickItem*> InteractiveItems;
        bool bMaximizeHovered = false;
        bool bMaximizePressed = false;
        bool bInstalled = false;
        /** Resize border width in logical pixels. */
        static constexpr qreal BorderWidth = 6.0;
    };
} // namespace unsignedhx
