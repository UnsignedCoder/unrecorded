#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest>

#include "app/Public/Shell/WindowChrome.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

using namespace unsignedhx;

/** Shell pieces that need a real window (a GUI application, unlike AppBridgeTests). */
class ShellTests : public QObject {
    Q_OBJECT

private slots:
    /**
     * Crash report 2026-11-26 (crash-20261126-155527): Qt hands native filters queued messages
     * from QEventDispatcherWin32::processEvents with a null result pointer. Hovering the
     * maximise button queues WM_NCMOUSEMOVE(HTMAXBUTTON), and the filter wrote *Result.
     */
    void WindowChromeHandlesQueuedMessagesWithoutAResult() {
#ifdef Q_OS_WIN
        QQuickWindow Window;
        Window.resize(800, 600);
        QQuickItem MaxButton(Window.contentItem());
        MaxButton.setPosition({700, 0});
        MaxButton.setSize({46, 40});
        WindowChrome Chrome;
        Chrome.setProperty("maximizeButton", QVariant::fromValue(&MaxButton));
        Chrome.SetWindow(&Window);
        Window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&Window));

        MSG Msg{};
        Msg.hwnd = reinterpret_cast<HWND>(Window.winId());
        Msg.message = WM_NCMOUSEMOVE;
        Msg.wParam = HTMAXBUTTON;
        QVERIFY(Chrome.nativeEventFilter("windows_generic_MSG", &Msg, nullptr)); // used to be an access violation
        QVERIFY(Chrome.IsMaximizeHovered());
        Msg.message = WM_NCLBUTTONDOWN;
        QVERIFY(Chrome.nativeEventFilter("windows_generic_MSG", &Msg, nullptr));
        qintptr Result = 42;
        Msg.message = WM_NCMOUSEMOVE;
        QVERIFY(Chrome.nativeEventFilter("windows_generic_MSG", &Msg, &Result)); // the window procedure's call
        QCOMPARE(Result, qintptr{0});
#else
        QSKIP("Windows only");
#endif
    }
};

QTEST_MAIN(ShellTests)
#include "ShellTests.moc"
