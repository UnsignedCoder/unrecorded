#include <QDir>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlIncubator>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest>

#include <memory>

#include "app/Public/Shell/StartupIncubation.h"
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

    /**
     * ADR-0210: the shell is incubated in slices while the startup animation plays, then the
     * window's own controller takes over (the page builds of ADR-0039 keep their behaviour).
     */
    void StartupIncubationBuildsInSlicesThenHandsOver() {
        QQmlEngine Qml;
        StartupIncubation Incubation(2);
        Qml.setIncubationController(&Incubation);
        // Many sibling objects: the object creator can stop between any two of them.
        QByteArray Source = "import QtQuick\nItem {\n";
        for (int I = 0; I < 4000; ++I) {
            Source += "  Item { width: " + QByteArray::number(I) + "; height: width * 2 }\n";
        }
        Source += "}\n";
        QQmlComponent Component(&Qml);
        Component.setData(Source, QUrl::fromLocalFile(QDir::temp().filePath(QStringLiteral("ytm-shell-tests-Many.qml"))));
        QTRY_VERIFY_WITH_TIMEOUT(!Component.isLoading(), 20000); // the QtQuick import resolves asynchronously
        QVERIFY2(Component.isReady(), qPrintable(Component.errorString()));
        QQmlIncubator Incubator(QQmlIncubator::Asynchronous);
        Component.create(Incubator);
        QVERIFY(!Incubator.isReady()); // nothing is built inside create(): the slices do it
        QTRY_VERIFY_WITH_TIMEOUT(Incubator.isReady(), 20000);
        QVERIFY2(Incubation.GetSlices() >= 2, qPrintable(QString::number(Incubation.GetSlices())));
        std::unique_ptr<QObject> Root(Incubator.object());
        QCOMPARE(qobject_cast<QQuickItem*>(Root.get())->childItems().size(), qsizetype{4000});

        QQuickWindow Window;
        Incubation.HandOver(&Window);
        QTRY_VERIFY(Incubation.IsHandedOver());
        QCOMPARE(Qml.incubationController(), Window.incubationController());
    }

    /** HandOver while something is still incubating waits for it to finish. */
    void StartupIncubationHandOverWaitsForTheIncubation() {
        QQmlEngine Qml;
        StartupIncubation Incubation(1);
        Qml.setIncubationController(&Incubation);
        QByteArray Source = "import QtQuick\nItem {\n";
        for (int I = 0; I < 3000; ++I) {
            Source += "  Item { width: " + QByteArray::number(I) + " }\n";
        }
        Source += "}\n";
        QQmlComponent Component(&Qml);
        Component.setData(Source, QUrl::fromLocalFile(QDir::temp().filePath(QStringLiteral("ytm-shell-tests-Many2.qml"))));
        QTRY_VERIFY_WITH_TIMEOUT(!Component.isLoading(), 20000);
        QVERIFY2(Component.isReady(), qPrintable(Component.errorString()));
        QQmlIncubator Incubator(QQmlIncubator::Asynchronous);
        Component.create(Incubator);
        QQuickWindow Window;
        Incubation.HandOver(&Window);
        QVERIFY(!Incubation.IsHandedOver()); // still incubating: ours keeps going
        QTRY_VERIFY_WITH_TIMEOUT(Incubator.isReady(), 20000);
        QTRY_VERIFY(Incubation.IsHandedOver());
        QCOMPARE(Qml.incubationController(), Window.incubationController());
        delete Incubator.object();
    }
};

QTEST_MAIN(ShellTests)
#include "ShellTests.moc"
