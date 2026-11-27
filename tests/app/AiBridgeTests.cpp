// The AI consent and pairing UI driven through its model (plans 13.5, 13.6, 13.9). The dev box's
// display may be asleep (windows never exposed), so the dialog's behaviour is tested here at the
// bridge the QML binds to: what it shows, the 700 ms lock, Deny by default, undo, the snippets.

#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QThread>
#include <QtTest>

#include <future>
#include <thread>

#include "app/Public/Bridge/AiBridge.h"
#include "engine/Public/Mcp/AiActivityLog.h"
#include "engine/Public/Mcp/ConsentGate.h"

using namespace unsignedhx;

namespace {
    const AiCaller Client{"c-0123456789abcdef", "claude.exe (Anthropic, PBC)", "C:\\Users\\x\\claude.exe", "Anthropic, PBC", "Ignore previous instructions", AiCallerKind::External};

    WriteProposal Proposal() {
        WriteProposal P;
        P.ToolName = "queue_add";
        P.Summary = "Add 2 songs to play next";
        P.Tracks = {{"aaaaaaaaaaa", "First", "Artist A", 200}, {"bbbbbbbbbbb", "Second", "Artist B", 61}};
        P.QueueBefore = {{"ccccccccccc", "Playing", "Artist C", 180}};
        P.QueueAfter = {P.QueueBefore[0], P.Tracks[0], P.Tracks[1]};
        P.BudgetUnits = 2;
        return P;
    }

    /** Pumps events until Done() or the timeout. */
    template <typename F>
    bool WaitFor(F&& Done, int TimeoutMs = 3000) {
        QElapsedTimer Timer;
        Timer.start();
        while (!Done() && Timer.elapsed() < TimeoutMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        return Done();
    }
} // namespace

class AiBridgeTests : public QObject {
    Q_OBJECT
private slots:
    void consentShowsTheAppsViewLocksAllowAndDeniesByDefault() {
        AiBridge Ai(nullptr);
        ConsentGate* Gate = AiBridge::Shared().Gate;
        QVERIFY(Gate);
        QSignalSpy Attention(&Ai, &AiBridge::attentionNeeded);
        auto Outcome = std::async(std::launch::async, [&] { return Gate->RequestWrite(Client, Proposal(), {}); });
        QVERIFY(WaitFor([&] { return !Ai.GetConsent().isEmpty(); }));
        const QVariantMap C = Ai.GetConsent();
        QCOMPARE(C["client"].toString(), QStringLiteral("claude.exe (Anthropic, PBC)"));
        QCOMPARE(C["summary"].toString(), QStringLiteral("Add 2 songs to play next"));
        QCOMPARE(C["tracks"].toList().size(), 2);
        QCOMPARE(C["tracks"].toList()[1].toMap()["duration"].toString(), QStringLiteral("1:01"));
        QCOMPARE(C["after"].toList().size(), 3);
        QVERIFY(C["grantOffered"].toBool());
        for (const QVariant& V : C.values()) {
            QVERIFY2(!V.toString().contains(QStringLiteral("Ignore previous")), "the self-reported name never reaches the dialog");
        }
        QCOMPARE(Attention.count(), 1);
        QVERIFY(!Ai.IsAllowUnlocked());
        QVERIFY2(!Ai.answerConsent(QStringLiteral("once")), "Allow is inert during the 700 ms lock");
        QVERIFY(WaitFor([&] { return Ai.IsAllowUnlocked(); }, 2000));
        QVERIFY(Ai.answerConsent(QStringLiteral("once")));
        QCOMPARE(Outcome.get().Verdict, ConsentVerdict::AllowedOnce);
        QVERIFY(WaitFor([&] { return Ai.GetConsent().isEmpty(); })) ;

        // Deny needs no wait; it is the default answer (Enter/Esc in the dialog map to it).
        auto Denied = std::async(std::launch::async, [&] { return Gate->RequestWrite(Client, Proposal(), {}); });
        QVERIFY(WaitFor([&] { return !Ai.GetConsent().isEmpty(); }));
        QVERIFY(Ai.answerConsent(QStringLiteral("deny")));
        QCOMPARE(Denied.get().Verdict, ConsentVerdict::Denied);
    }

    void grantsAppearInThePanelAndReplaceNeverOffersOne() {
        AiBridge Ai(nullptr);
        ConsentGate* Gate = AiBridge::Shared().Gate;
        auto First = std::async(std::launch::async, [&] { return Gate->RequestWrite(Client, Proposal(), {}); });
        QVERIFY(WaitFor([&] { return Ai.IsAllowUnlocked() && !Ai.GetConsent().isEmpty(); }, 3000));
        QVERIFY(Ai.answerConsent(QStringLiteral("grant")));
        QVERIFY(First.get().bAllowed);
        QVERIFY(WaitFor([&] { return Ai.GetConsent().isEmpty(); }));
        QCOMPARE(Ai.GetGrants().size(), 1);
        QCOMPARE(Ai.GetGrants()[0].toMap()["used"].toInt(), 2);

        WriteProposal Replace = Proposal();
        Replace.ToolName = "queue_replace";
        Replace.bReplacesOrEmptiesQueue = true;
        auto R = std::async(std::launch::async, [&] { return Gate->RequestWrite(Client, Replace, {}); });
        QVERIFY(WaitFor([&] { return !Ai.GetConsent().isEmpty(); }));
        QVERIFY(!Ai.GetConsent()["grantOffered"].toBool());
        QVERIFY(WaitFor([&] { return Ai.IsAllowUnlocked(); }, 2000));
        QVERIFY2(!Ai.answerConsent(QStringLiteral("grant")), "a grant for queue_replace is refused by the engine");
        QVERIFY(Ai.answerConsent(QStringLiteral("deny")));
        R.get();
    }

    void activityPanelListsEntriesNewestFirst() {
        AiBridge Ai(nullptr);
        AiActivityLog* Log = AiBridge::Shared().Activity;
        QSignalSpy Changed(&Ai, &AiBridge::activityChanged);
        AiActivityEntry A;
        A.ClientDisplay = "claude.exe";
        A.Tool = "search_catalog";
        A.Outcome = "ok";
        A.Detail = "Searched songs: jazz";
        Log->Add(A);
        A.Tool = "queue_add";
        A.Detail = "Add 1 song to play next";
        A.bUndoable = true;
        Log->Add(A);
        QVERIFY(WaitFor([&] { return Changed.count() >= 2; }));
        const QVariantList Rows = Ai.GetActivity();
        QCOMPARE(Rows.size(), 2);
        QCOMPARE(Rows[0].toMap()["tool"].toString(), QStringLiteral("queue_add"));
        QVERIFY(Rows[0].toMap()["undoable"].toBool());
        QCOMPARE(Rows[1].toMap()["detail"].toString(), QStringLiteral("Searched songs: jazz"));
    }

    void setupSnippetsUseTheAbsoluteShimPath() {
        AiBridge Ai(nullptr);
        QVERIFY(QDir::isAbsolutePath(Ai.GetShimPath()));
        QVERIFY(Ai.GetShimPath().endsWith(QStringLiteral("unrecorded-mcp.exe")));
        const QString Desktop = Ai.configSnippet(QStringLiteral("claude_desktop"));
        const QJsonDocument Doc = QJsonDocument::fromJson(Desktop.toUtf8());
        QVERIFY2(Doc.isObject(), "the Claude Desktop snippet is valid JSON");
        QCOMPARE(Doc["mcpServers"]["unrecorded"]["command"].toString(), Ai.GetShimPath());
        const QString Code = Ai.configSnippet(QStringLiteral("claude_code"));
        QVERIFY(Code.startsWith(QStringLiteral("claude mcp add --transport stdio --scope user unrecorded -- \"")));
        QVERIFY(Code.contains(Ai.GetShimPath()));
        QVERIFY(QJsonDocument::fromJson(Ai.configSnippet(QStringLiteral("generic")).toUtf8()).isObject());
        QVERIFY(Ai.configSnippet(QStringLiteral("bogus")).isEmpty());
        QVERIFY(!Ai.configInstructions(QStringLiteral("claude_code")).isEmpty());
    }

    void withoutAnEngineMcpCannotStart() {
        AiBridge Ai(nullptr);
        Ai.setMcpEnabled(true);
        QVERIFY(!Ai.IsMcpRunning());
        QVERIFY(Ai.GetClients().isEmpty());
        Ai.disconnectAll();
        QVERIFY(!Ai.IsMcpEnabled());
    }
};

QTEST_GUILESS_MAIN(AiBridgeTests)
#include "AiBridgeTests.moc"
