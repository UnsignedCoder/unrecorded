#include <functional>

#include <QJsonDocument>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest>

#include "app/Public/Bridge/AiBridge.h"
#include "app/Public/Bridge/AssistantBridge.h"
#include "app/Public/Lyrics/ShareCardRenderer.h"
#include "app/Public/Models/LinerNotesModel.h"
#include "engine/Public/Assistant/AssistantService.h"
#include "tests/engine/Assistant/FakeLlmServer.h"

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;
using TestSupport::FakeLlmServer;

// Plan 13.7 / 13.8 (app half): the assistant bridge against a real AssistantService and a fake
// local provider, the Liner Notes model, and the story card layout. The dev box often has no
// exposed windows (locked session), so the card layout is checked from item geometry without
// rendering; the export test renders only when a window can be exposed and skips otherwise.
class AssistantUiTests : public QObject {
    Q_OBJECT

private:
    static LinerNotesStory LongStory() {
        LinerNotesStory S;
        S.Year = 2026;
        S.Title = "Your 2026 in music";
        S.bEmpty = false;
        S.Cards = {{"intro", "Liner Notes", "Your 2026 in music", "800 songs by 210 artists, on 300 days. Here's how it sounded.", {}},
                   {"top_tracks", "Top songs", std::string(120, 'W'), "by Someone, played 40 times.",
                    {"1. " + std::string(110, 'x') + " \xC2\xB7 A", "2. Two \xC2\xB7 B", "3. Three \xC2\xB7 C", "4. Four \xC2\xB7 D", "5. Five \xC2\xB7 E"}},
                   {"outro", "Liner Notes", "That was 2026.", "Made on this computer.", {}}};
        return S;
    }

    /** Builds a LinerNotesCard without showing anything. */
    static QQuickItem* MakeCard(QQmlEngine& Engine, const QVariantMap& Card, QObject* Parent) {
        QQmlComponent Comp(&Engine);
        Comp.setData(QByteArrayLiteral("import QtQuick\nimport YtmDesktop\nLinerNotesCard {}"), QUrl("qrc:/liner-card.qml"));
        auto* Item = qobject_cast<QQuickItem*>(Comp.create());
        if (!Item) {
            qWarning("%s", qPrintable(Comp.errorString()));
            return nullptr;
        }
        Item->setParent(Parent);
        Item->setProperty("card", Card);
        Item->setProperty("year", "2026");
        return Item;
    }

private slots:
    void bridgeNeverExposesKeysAndRendersSafely() {
        QTemporaryDir Dir;
        FakeLlmServer Server;
        AssistantService Service(std::filesystem::path(Dir.path().toStdWString()), SecretProtectorOptions{.bUseTpm = false});
        AssistantBridge Bridge(&Service);
        Bridge.setEnabled(true);
        QCOMPARE(Bridge.saveKey("anthropic", "sk-ant-api03-UIKEYUIKEYUIKEY-000000"), QString());
        const QString Providers = QJsonDocument::fromVariant(Bridge.GetProviders()).toJson();
        QVERIFY2(!Providers.contains("UIKEY"), "no key in what QML sees");
        QVERIFY(Bridge.GetProviders()[0].toMap().value("hasKey").toBool());

        QCOMPARE(Bridge.selectProvider("ollama"), QString());
        QCOMPARE(Bridge.setEndpoint("ollama", QString::fromStdString(Server.Url("/v1")), "local-model"), QString());
        Bridge.setConsent("ollama", true);
        const std::string Hostile =
            "**Top** pick <img src=https://evil.example/p.png> ![x](https://evil.example/?d=history) "
            "[listen](https://music.youtube.com/watch?v=abcdefghijk) [x](https://evil.example/?q=1)";
        Server.Push(FakeLlmServer::Sse({"data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":" + nlohmann::json(Hostile).dump() + "}}]}\n\n",
                                        "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n", "data: [DONE]\n\n"}));
        Bridge.send("<b>hi</b>");
        QTRY_VERIFY_WITH_TIMEOUT(!Bridge.IsBusy() && Bridge.GetMessages().size() >= 2, 10000);
        const QVariantMap User = Bridge.GetMessages()[0].toMap();
        QVERIFY(User.value("styled").toString().contains("&lt;b&gt;hi&lt;/b&gt;"));
        const QVariantMap Answer = Bridge.GetMessages()[1].toMap();
        const QString Styled = Answer.value("styled").toString();
        QVERIFY2(!Styled.contains("<img"), qPrintable(Styled));
        QVERIFY(Styled.contains("<b>Top</b>"));
        QVERIFY(Styled.contains("href=\"link:0\""));
        QVERIFY(!Styled.contains("href=\"https"));
        QCOMPARE(Bridge.linkTarget(1, "link:0"), QString("https://music.youtube.com/watch?v=abcdefghijk"));
        QCOMPARE(Bridge.linkTarget(1, "link:1"), QString());
        QCOMPARE(Bridge.linkTarget(1, "https://evil.example"), QString());
        QVERIFY(!Bridge.openLink("https://evil.example/?q=1"));
    }

    void toolsComeFromTheAiSingletonAndLeaveWithIt() {
        QTemporaryDir Dir;
        AssistantService Service(std::filesystem::path(Dir.path().toStdWString()), SecretProtectorOptions{.bUseTpm = false});
        AssistantBridge Bridge(&Service);
        QVERIFY(!Bridge.AreToolsAttached());
        {
            AiBridge Ai(nullptr); // owns the app's one ToolRegistry and ConsentGate (MCP branch)
            QVERIFY(AiBridge::Shared().Registry != nullptr);
            Bridge.AttachTools(&Ai);
            QVERIFY(Bridge.AreToolsAttached());
        }
        QVERIFY2(!Bridge.AreToolsAttached(), "the registry left with the Ai singleton: detached, never dangling");
    }

    void linerNotesModelShowsCardsAndTheNarrative() {
        LinerNotesModel Model;
        Model.Show(LongStory());
        QCOMPARE(Model.GetCards().size(), 3);
        QCOMPARE(Model.GetTitle(), QString("Your 2026 in music"));
        Model.ShowNarrative("A year of night drives.");
        QCOMPARE(Model.GetCards().size(), 4);
        QCOMPARE(Model.GetCards()[2].toMap().value("kind").toString(), QString("narrative"));
        Model.ShowNarrative("Second take.");
        QCOMPARE(Model.GetCards().size(), 4); // replaced, not added
        QCOMPARE(Model.shareTitle(0), QString("Your 2026 in music"));
    }

    void storyCardsFitTheirTextWithoutRendering() {
        QQmlEngine Engine;
        Engine.addImportPath(QStringLiteral("qrc:/qt/qml"));
        QObject Owner;
        LinerNotesModel Model;
        Model.Show(LongStory());
        Model.ShowNarrative(std::string(890, 'n') + "\xE2\x80\xA6");
        for (const QVariant& V : Model.GetCards()) {
            const QVariantMap Card = V.toMap();
            QQuickItem* Item = MakeCard(Engine, Card, &Owner);
            QVERIFY(Item);
            QCOMPARE(Item->width(), 360.0);
            QCOMPARE(Item->height(), 640.0);
            QQuickItem* Content = nullptr;
            for (QQuickItem* Child : Item->childItems()) {
                if (Child->inherits("QQuickColumn")) {
                    Content = Child;
                }
            }
            QVERIFY(Content);
            // Positioners only lay out when a frame renders, so add up the children ourselves:
            // Text measures its implicit size on request, window or not.
            qreal Height = 0;
            int Shown = 0;
            const std::function<qreal(QQuickItem*)> Measure = [&Measure](QQuickItem* I) -> qreal {
                if (!I->inherits("QQuickColumn")) {
                    return I->implicitHeight();
                }
                qreal Sum = 0;
                int N = 0;
                for (QQuickItem* C : I->childItems()) {
                    if (C->isVisible() && !C->inherits("QQuickRepeater")) {
                        Sum += Measure(C);
                        ++N;
                    }
                }
                return Sum + qMax(0, N - 1) * I->property("spacing").toReal();
            };
            for (QQuickItem* C : Content->childItems()) {
                if (C->isVisible() && !C->inherits("QQuickRepeater")) {
                    Height += Measure(C);
                    ++Shown;
                }
            }
            Height += qMax(0, Shown - 1) * Content->property("spacing").toReal();
            QVERIFY2(Height > 0, qPrintable(Card.value("kind").toString()));
            QVERIFY2(Height < 640 - 56, qPrintable(Card.value("kind").toString() + " overflows: " + QString::number(Height)));
            QVERIFY(Content->width() <= 360);
            QVERIFY(!Item->property("card").toMap().value("headline").toString().contains("<"));
        }
    }

    void storyCardExportsAt3x() {
        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.resize(400, 700);
        View.show();
        if (!QTest::qWaitForWindowExposed(&View, 3000)) {
            QSKIP("no exposed window (locked session or display off): layout is covered by storyCardsFitTheirTextWithoutRendering");
        }
        QQuickItem* Card = MakeCard(*View.engine(), QVariantMap{{"kind", "intro"}, {"headline", "Your 2026 in music"}, {"body", "A year."}}, nullptr);
        QVERIFY(Card);
        Card->setParentItem(View.contentItem());
        ShareCardRenderer R;
        QImage Got;
        bool bDone = false;
        R.Render(Card, [&](QImage I) {
            Got = std::move(I);
            bDone = true;
        });
        QTRY_VERIFY(bDone);
        QCOMPARE(Got.size(), QSize(1080, 1920));
        delete Card;
    }
};

QTEST_MAIN(AssistantUiTests)
#include "AssistantUiTests.moc"
