#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>

#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest>

#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Lyrics/LyricsBackend.h"
#include "app/Public/Lyrics/LyricsModel.h"
#include "app/Public/Lyrics/ShareCardRenderer.h"

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;

namespace {
    /** Test-only stand-in for Lyrics::Locate (the engine owns the real one): line by start time, word by start time. */
    Lyrics::Cursor FakeLocate(const Lyrics::Document& Doc, const std::int64_t Pos) {
        Lyrics::Cursor C;
        for (std::size_t I = 0; I < Doc.Lines.size(); ++I) {
            if (Doc.Lines[I].StartMs <= Pos) {
                C.LineIndex = static_cast<int>(I);
            }
        }
        if (C.LineIndex < 0) {
            return C;
        }
        const Lyrics::Line& L = Doc.Lines[static_cast<std::size_t>(C.LineIndex)];
        C.LineProgress = L.EndMs > L.StartMs ? std::clamp(static_cast<float>(Pos - L.StartMs) / static_cast<float>(L.EndMs - L.StartMs), 0.0f, 1.0f) : 1.0f;
        for (std::size_t W = 0; W < L.Words.size(); ++W) {
            if (L.Words[W].StartMs <= Pos) {
                C.WordIndex = static_cast<int>(W);
                const auto& Wd = L.Words[W];
                C.WordProgress = Wd.EndMs > Wd.StartMs ? std::clamp(static_cast<float>(Pos - Wd.StartMs) / static_cast<float>(Wd.EndMs - Wd.StartMs), 0.0f, 1.0f) : 1.0f;
            }
        }
        C.bInGap = L.Text.empty();
        C.GapProgress = C.bInGap ? C.LineProgress : 0.0f;
        return C;
    }

    /** Three synced lines, 2 s each, verses 0, 0, 1; the second line word-timed. */
    Lyrics::Document SyncedDoc() {
        Lyrics::Document D;
        D.VideoId = "vid";
        D.bSynced = true;
        D.bWordTimed = true;
        D.Attribution = "LRCLIB";
        D.Lines.push_back({1000, 3000, "aa bbbb cc", {}, 0});
        D.Lines.push_back({3000, 5000, "one two", {{3000, 4000, "one "}, {4000, 5000, "two"}}, 0});
        D.Lines.push_back({5000, 7000, "third line", {}, 1});
        return D;
    }

    /** A backend whose fetch is answered by the test. */
    struct FakeBackend {
        std::vector<std::pair<std::string, LyricsBackend::FetchDone>> Pending;
        std::vector<std::pair<std::string, std::int64_t>> Offsets;
        std::int64_t ClockMs = 0;
        std::vector<std::int64_t> LocateCalls;

        LyricsBackend Make() {
            LyricsBackend B;
            B.Fetch = [this](const std::string& Id, LyricsBackend::FetchDone Done) { Pending.emplace_back(Id, std::move(Done)); };
            B.SetOffset = [this](const std::string& Id, const std::int64_t Off) { Offsets.emplace_back(Id, Off); };
            B.Clock = [this] { return ClockMs; };
            B.Locate = [this](const Lyrics::Document& D, const std::int64_t Pos) {
                LocateCalls.push_back(Pos);
                return FakeLocate(D, Pos);
            };
            return B;
        }
    };

    /** Max per-channel difference and the share of pixels differing by more than Tolerance. */
    std::pair<int, double> Compare(const QImage& A, const QImage& B, const int Tolerance) {
        const QImage X = A.convertToFormat(QImage::Format_ARGB32);
        const QImage Y = B.convertToFormat(QImage::Format_ARGB32);
        int Max = 0;
        qint64 Bad = 0;
        for (int Row = 0; Row < X.height(); ++Row) {
            const QRgb* P = reinterpret_cast<const QRgb*>(X.constScanLine(Row));
            const QRgb* Q2 = reinterpret_cast<const QRgb*>(Y.constScanLine(Row));
            for (int Col = 0; Col < X.width(); ++Col) {
                const int D = std::max({std::abs(qRed(P[Col]) - qRed(Q2[Col])), std::abs(qGreen(P[Col]) - qGreen(Q2[Col])), std::abs(qBlue(P[Col]) - qBlue(Q2[Col]))});
                Max = std::max(Max, D);
                Bad += D > Tolerance ? 1 : 0;
            }
        }
        return {Max, static_cast<double>(Bad) / (static_cast<double>(X.width()) * X.height())};
    }
} // namespace

/** Lyrics view model, share-card fit, renderer and the golden card (plan 8.4 to 8.6). */
class LyricsTests : public QObject {
    Q_OBJECT

private slots:
    void PlainLyricsBecomeAnUnsyncedDocumentWithVerses() {
        const Lyrics::Document D = PlainLyricsToDocument("v", "One\r\nTwo\n\n\nThree\n  \nFour\n", "Source: X");
        QCOMPARE(D.Lines.size(), std::size_t{4});
        QVERIFY(!D.bSynced);
        QCOMPARE(D.Lines[0].Text, std::string("One"));
        QCOMPARE(D.Lines[1].Verse, 0);
        QCOMPARE(D.Lines[2].Verse, 1);
        QCOMPARE(D.Lines[3].Verse, 2);
        QCOMPARE(D.Attribution, std::string("Source: X"));
        QVERIFY(PlainLyricsToDocument("v", "", "").Lines.empty());
    }

    void FetchesLazilyOncePerTrackAndDropsStaleReplies() {
        FakeBackend F;
        LyricsModel M(F.Make());
        M.setProperty("videoId", QStringLiteral("a"));
        QCOMPARE(F.Pending.size(), std::size_t{0}); // not shown yet: no request
        M.setProperty("active", true);
        QCOMPARE(F.Pending.size(), std::size_t{1});
        QCOMPARE(M.GetStatus(), QStringLiteral("loading"));
        M.setProperty("videoId", QStringLiteral("b")); // track changed mid-flight
        auto StaleDone = std::move(F.Pending[0].second);
        StaleDone(std::optional<Lyrics::Document>{SyncedDoc()});
        QTRY_COMPARE(F.Pending.size(), std::size_t{2}); // the old reply is dropped and "b" is fetched once
        QCOMPARE(F.Pending[1].first, std::string("b"));
        QCOMPARE(M.rowCount(), 0);
        F.Pending[1].second(std::optional<Lyrics::Document>{});
        QTRY_COMPARE(M.GetStatus(), QStringLiteral("none"));
        M.setProperty("active", false);
        M.setProperty("active", true);
        QCOMPARE(F.Pending.size(), std::size_t{2}); // "none" is an answer: no refetch

        M.setProperty("videoId", QStringLiteral("c"));
        QCOMPARE(F.Pending.size(), std::size_t{3});
        F.Pending[2].second(std::unexpected(MakeError(ErrorCode::NetworkUnavailable, "offline")));
        QTRY_COMPARE(M.GetStatus(), QStringLiteral("error"));
        QCOMPARE(M.GetError(), QStringLiteral("offline"));
        M.setProperty("active", false);
        M.setProperty("active", true);
        QCOMPARE(F.Pending.size(), std::size_t{3}); // no retry loop
        M.reload();
        QCOMPARE(F.Pending.size(), std::size_t{4});
        F.Pending[3].second(std::optional<Lyrics::Document>{SyncedDoc()});
        QTRY_COMPARE(M.GetStatus(), QStringLiteral("ready"));
        QCOMPARE(M.rowCount(), 3);
        QCOMPARE(M.GetAttribution(), QStringLiteral("LRCLIB"));
    }

    void CursorFillAndOffset() {
        FakeBackend F;
        LyricsModel M(F.Make());
        M.ApplyDocument(SyncedDoc());
        M.SetPreviewPositionMs(500);
        QCOMPARE(M.GetLineIndex(), -1);
        // Line-timed fill spreads by characters: "aa bbbb cc" = 2/8, 6/8, 8/8.
        M.SetPreviewPositionMs(1000 + 1000); // 50 %: in "bbbb", (0.5 - 0.25) / 0.5 = 0.5
        QCOMPARE(M.GetLineIndex(), 0);
        QCOMPARE(M.GetFillWord(), 1);
        QVERIFY(std::abs(M.GetFillProgress() - 0.5) < 0.01);
        // Word-timed line: Locate's word cursor passes through.
        M.SetPreviewPositionMs(4500);
        QCOMPARE(M.GetLineIndex(), 1);
        QCOMPARE(M.GetFillWord(), 1);
        QVERIFY(std::abs(M.GetFillProgress() - 0.5) < 0.01);
        // Offset: positive = lyrics later; Locate gets position - offset, seek goes to start + offset.
        M.nudgeOffset(50);
        M.nudgeOffset(50);
        QCOMPARE(M.GetOffsetMs(), qint64{100});
        QCOMPARE(F.LocateCalls.back(), std::int64_t{4400});
        QCOMPARE(F.Offsets.back(), (std::pair<std::string, std::int64_t>{"vid", 100}));
        QCOMPARE(M.seekTarget(2), qint64{5100});
        QCOMPARE(M.seekTarget(9), qint64{-1});
        M.nudgeOffset(100000);
        QCOMPARE(M.GetOffsetMs(), LyricsModel::MaxOffsetMs);
    }

    void UnsyncedDocumentsNeverHighlight() {
        FakeBackend F;
        LyricsModel M(F.Make());
        M.ApplyDocument(PlainLyricsToDocument("v", "a\nb", ""));
        M.SetPreviewPositionMs(5000);
        QCOMPARE(M.GetLineIndex(), -1);
        QVERIFY(F.LocateCalls.empty());
        QCOMPARE(M.seekTarget(0), qint64{-1});
    }

    void EmitsOnlyWhatChangedPerFrame() {
        FakeBackend F;
        LyricsModel M(F.Make());
        M.ApplyDocument(SyncedDoc());
        QSignalSpy Line(&M, &LyricsModel::cursorChanged);
        QSignalSpy Progress(&M, &LyricsModel::progressChanged);
        QSignalSpy Word(&M, &LyricsModel::fillWordChanged);
        M.SetPreviewPositionMs(1100);
        M.tick();
        M.tick(); // same position: nothing
        QCOMPARE(Line.count(), 1);
        QCOMPARE(Progress.count(), 1);
        M.SetPreviewPositionMs(1200); // same word, more fill
        QCOMPARE(Line.count(), 1);
        QCOMPARE(Progress.count(), 2);
        QCOMPARE(Word.count(), 1);
    }

    void ClockInterpolatesBetweenReadsAndReanchorsOnJumps() {
        FakeBackend F;
        LyricsModel M(F.Make());
        qint64 Now = 0;
        M.SetElapsedSourceForTesting([&] { return Now; });
        M.ApplyDocument(SyncedDoc());
        M.SetPlaying(true);
        F.ClockMs = 1000;
        M.tick();
        QCOMPARE(M.GetPositionMs(), qint64{1000});
        Now = 50;
        F.ClockMs = 1000; // a coarse clock: not moved yet
        M.tick();
        QCOMPARE(M.GetPositionMs(), qint64{1050}); // interpolated (no read yet)
        Now = 120;
        M.tick(); // read: repeat of 1000, ignored
        QCOMPARE(M.GetPositionMs(), qint64{1120});
        Now = 240;
        F.ClockMs = 1250; // within tolerance of the prediction (1240): kept
        M.tick();
        QCOMPARE(M.GetPositionMs(), qint64{1240});
        Now = 360;
        F.ClockMs = 6000; // a seek elsewhere: re-anchor
        M.tick();
        QCOMPARE(M.GetPositionMs(), qint64{6000});
        M.SetPlaying(false);
        Now = 2000;
        F.ClockMs = 6000;
        M.tick();
        QCOMPARE(M.GetPositionMs(), qint64{6000}); // paused: no drift
        M.resync(3000);
        QCOMPARE(M.GetPositionMs(), qint64{3000});
        QCOMPARE(M.GetLineIndex(), 1);
    }

    void SelectionClickShiftDragVerse() {
        FakeBackend F;
        LyricsModel M(F.Make());
        Lyrics::Document D = SyncedDoc();
        D.Lines.push_back({7000, 9000, "fourth", {}, 1});
        D.Lines.push_back({9000, 11000, "fifth", {}, 2});
        M.ApplyDocument(D);
        M.clickSelect(0, false);
        QCOMPARE(M.GetSelectedCount(), 1);
        M.clickSelect(2, true); // shift: 0..2
        QCOMPARE(M.GetSelectedCount(), 3);
        QCOMPARE(M.GetSelectedLines(), (QStringList{"aa bbbb cc", "one two", "", "third line"})); // verse break
        M.clickSelect(1, false); // the middle of the block: no split (ADR-0183)
        QCOMPARE(M.GetSelectedCount(), 3);
        M.clickSelect(0, false); // an end: deselected
        QCOMPARE(M.GetSelectedLines(), (QStringList{"one two", "", "third line"}));
        M.clearSelection();
        M.beginDragSelect(4);
        M.dragSelectTo(3);
        QCOMPARE(M.GetSelectedCount(), 2);
        M.dragSelectTo(4); // dragging back shrinks to the base + range
        QCOMPARE(M.GetSelectedCount(), 1);
        M.selectVerse(2); // verse 1 (rows 2 and 3) touches row 4
        QCOMPARE(M.GetSelectedLines(), (QStringList{"third line", "fourth", "", "fifth"}));
        QVERIFY(M.data(M.index(3), LyricsModel::SelectedRole).toBool());
        M.selectAll();
        QCOMPARE(M.GetSelectedCount(), 5); // no line limit
    }

    /** The share selection is always one block of consecutive lines (ADR-0183). */
    void SelectionStaysContiguous() {
        FakeBackend F;
        LyricsModel M(F.Make());
        Lyrics::Document D;
        D.bSynced = true;
        for (int I = 0; I < 10; ++I) {
            D.Lines.push_back({1000 + I * 1000, 2000 + I * 1000, "line " + std::to_string(I), {}, I / 3}); // verses 0-2, 3-5, 6-8, 9
        }
        M.ApplyDocument(D);
        const auto Contiguous = [&M] {
            int First = -1, Last = -1, Count = 0;
            for (int R = 0; R < M.rowCount(); ++R) {
                if (M.isSelected(R)) {
                    First = First < 0 ? R : First;
                    Last = R;
                    ++Count;
                }
            }
            return Count == 0 || Last - First + 1 == Count;
        };
        const auto Rows = [&M] {
            QList<int> Out;
            for (int R = 0; R < M.rowCount(); ++R) {
                if (M.isSelected(R)) Out << R;
            }
            return Out;
        };
        // Nothing selected: any line starts the block, every line is selectable.
        QVERIFY(M.isSelectable(7));
        M.clickSelect(3, false);
        QCOMPARE(Rows(), (QList<int>{3}));
        QVERIFY(M.data(M.index(2), LyricsModel::SelectableRole).toBool());
        QVERIFY(!M.data(M.index(5), LyricsModel::SelectableRole).toBool());
        // A line that doesn't touch the block changes nothing.
        M.clickSelect(5, false);
        QCOMPARE(Rows(), (QList<int>{3}));
        // Next to it: extends, above and below.
        M.clickSelect(4, false);
        M.clickSelect(2, false);
        QCOMPARE(Rows(), (QList<int>{2, 3, 4}));
        QVERIFY(Contiguous());
        // The middle can't be deselected; the ends can.
        M.clickSelect(3, false);
        QCOMPARE(Rows(), (QList<int>{2, 3, 4}));
        M.clickSelect(4, false);
        QCOMPARE(Rows(), (QList<int>{2, 3}));
        // Shift+click fills the gap.
        M.clickSelect(7, true);
        QCOMPARE(Rows(), (QList<int>{2, 3, 4, 5, 6, 7}));
        QVERIFY(Contiguous());
        // A verse that doesn't touch the block is refused; one that touches it joins.
        M.clearSelection();
        M.clickSelect(0, false);
        M.selectVerse(7); // verse 2 (rows 6-8): not touching row 0
        QCOMPARE(Rows(), (QList<int>{0}));
        M.selectVerse(1); // verse 0 (rows 0-2)
        QCOMPARE(Rows(), (QList<int>{0, 1, 2}));
        M.selectVerse(4); // verse 1 (rows 3-5) touches row 2
        QCOMPARE(Rows(), (QList<int>{0, 1, 2, 3, 4, 5}));
        // A drag can't start away from the block.
        M.beginDragSelect(9);
        M.dragSelectTo(8);
        QCOMPARE(Rows(), (QList<int>{0, 1, 2, 3, 4, 5}));
        M.beginDragSelect(6);
        M.dragSelectTo(8);
        QCOMPARE(Rows(), (QList<int>{0, 1, 2, 3, 4, 5, 6, 7, 8}));
        // Deselecting the ends one by one never splits; emptying it frees the next pick.
        for (int R = 0; R < 9; ++R) {
            M.clickSelect(R, false);
            QVERIFY(Contiguous());
        }
        QCOMPARE(M.GetSelectedCount(), 0);
        M.clickSelect(9, false);
        QCOMPARE(Rows(), (QList<int>{9}));
        M.selectAll();
        QCOMPARE(M.GetSelectedCount(), 10);
        QVERIFY(Contiguous());
    }

    void ShowDocumentIsCappedPlainData() {
        LyricsModel M(LyricsBackend{});
        QVariantList Lines;
        for (int I = 0; I < 2500; ++I) {
            Lines << QVariantMap{{"text", QString(3000, QLatin1Char('x'))}, {"startMs", I * 1000}};
        }
        M.showDocument({{"synced", true}, {"lines", Lines}, {"offsetMs", 99999}});
        QCOMPARE(M.rowCount(), 2000);
        QCOMPARE(M.data(M.index(0), LyricsModel::TextRole).toString().size(), 2000);
        QCOMPARE(M.GetOffsetMs(), LyricsModel::MaxOffsetMs);
    }

    void FitShrinksThenOffersTallOrPages() {
        ShareCardRenderer R;
        const QString Family = QStringLiteral("Segoe UI");
        const QVariantMap Short = R.fitLyrics({"A short line"}, 304, 236, Family, 700, 32, 16);
        QVERIFY(Short.value("fits").toBool());
        QCOMPARE(Short.value("pixelSize").toInt(), 32);
        QStringList Many;
        for (int I = 0; I < 12; ++I) {
            Many << QStringLiteral("Line number %1 is a fairly ordinary lyric").arg(I);
        }
        const QVariantMap Mid = R.fitLyrics(Many, 304, 476, Family, 700, 32, 16); // 9:16 box
        QVERIFY(Mid.value("fits").toBool());
        QVERIFY(Mid.value("pixelSize").toInt() < 32 && Mid.value("pixelSize").toInt() >= 16);
        QStringList Song;
        for (int V = 0; V < 6; ++V) {
            for (int I = 0; I < 6; ++I) {
                Song << QStringLiteral("Verse %1 line %2 goes on for a while").arg(V).arg(I);
            }
            Song << QString();
        }
        Song.removeLast();
        const QVariantMap Long = R.fitLyrics(Song, 304, 236, Family, 700, 32, 16);
        QVERIFY(!Long.value("fits").toBool());
        QCOMPARE(Long.value("pixelSize").toInt(), 16);
        QVERIFY(Long.value("tallHeight").toReal() > 236);
        const QVariantList Pages = Long.value("pages").toList();
        QVERIFY(Pages.size() > 1);
        QStringList Joined;
        for (const QVariant& P : Pages) {
            const QStringList Page = P.toStringList();
            QVERIFY(!Page.first().isEmpty() && !Page.last().isEmpty()); // no blank edges
            const QVariantMap One = R.fitLyrics(Page, 304, 236, Family, 700, 16, 16);
            QVERIFY2(One.value("fits").toBool(), "every page fits at the minimum size");
            for (const QString& L : Page) {
                if (!L.isEmpty()) {
                    Joined << L;
                }
            }
        }
        QStringList Expected = Song;
        Expected.removeAll(QString());
        QCOMPARE(Joined, Expected); // every line, in order, once
    }

    void SavePathsStayWhereTheUserPicked() {
        QCOMPARE(ShareCardRenderer::SavePathFor(QUrl("https://example.com/x.png")), QString());
        QCOMPARE(ShareCardRenderer::SavePathFor(QUrl::fromLocalFile("C:/a/b.png:evil")), QString());
        QCOMPARE(ShareCardRenderer::SavePathFor(QUrl::fromLocalFile("C:/a/card")), QStringLiteral("C:/a/card.png"));
        QCOMPARE(ShareCardRenderer::SavePathFor(QUrl::fromLocalFile("C:/a/../a/card.PNG")), QStringLiteral("C:/a/card.PNG"));
        QCOMPARE(ShareCardRenderer::PagePath("C:/a/card.png", 2), QStringLiteral("C:/a/card-page-3.png"));
        QCOMPARE(ShareCardRenderer::ShareFileName("AC/DC: Back?"), QStringLiteral("AC DC Back lyrics.png"));
        QCOMPARE(ShareCardRenderer::ShareFileName(""), QStringLiteral("Lyrics.png"));
        QTemporaryDir Dir;
        const QString P = Dir.filePath("x.png");
        QCOMPARE(ShareCardRenderer::UniquePath(P), P);
        QVERIFY(QFile(P).open(QIODevice::WriteOnly));
        QCOMPARE(ShareCardRenderer::UniquePath(P), Dir.filePath("x (2).png"));
    }

    void GoldenCardAndMultiPageSave() {
        // Fixed data, no network: a generated artwork file and fixed palette colours.
        QTemporaryDir Dir;
        QImage Art(256, 256, QImage::Format_RGB32);
        {
            QPainter Paint(&Art);
            QLinearGradient G(0, 0, 256, 256);
            G.setColorAt(0, QColor("#d0507a"));
            G.setColorAt(1, QColor("#2a3a8a"));
            Paint.fillRect(Art.rect(), G);
            Paint.fillRect(QRect(64, 64, 128, 128), QColor("#f0c040"));
        }
        const QString ArtPath = Dir.filePath("art.png");
        QVERIFY(Art.save(ArtPath));

        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeViewToRootObject);
        View.setColor(Qt::black);
        QQmlComponent Comp(View.engine());
        Comp.setData(QByteArrayLiteral("import QtQuick\nimport YtmDesktop\nShareCard {}"), QUrl("qrc:/golden.qml"));
        QQuickItem* Card = qobject_cast<QQuickItem*>(Comp.create());
        QVERIFY2(Card, qPrintable(Comp.errorString()));
        Card->setParentItem(View.contentItem());
        Card->setProperty("lines", QStringList{"We were singing", "under neon rain,", "", "every word", "a little louder"});
        Card->setProperty("template", "palette");
        Card->setProperty("aspect", "4:5");
        Card->setProperty("fontPx", 26);
        Card->setProperty("title", "Golden Hour Test");
        Card->setProperty("artist", "The Fixtures");
        Card->setProperty("artSource", QUrl::fromLocalFile(ArtPath).toString());
        Card->setProperty("paletteVibrant", QColor("#7a4be0"));
        Card->setProperty("paletteDominant", QColor("#2c2a52"));
        Card->setProperty("paletteDark", QColor("#14121f"));
        View.resize(400, 700);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        QTRY_VERIFY(Card->property("artReady").toBool());

        ShareCardRenderer R;
        QImage Got;
        bool bDone = false;
        R.Render(Card, [&](QImage I) {
            Got = std::move(I);
            bDone = true;
        });
        QTRY_VERIFY(bDone);
        QCOMPARE(Got.size(), QSize(1080, 1350));

        const QString Golden = QStringLiteral(YTM_GOLDEN_DIR "/share-card-palette-4x5.png");
        if (qEnvironmentVariableIsSet("YTM_UPDATE_GOLDEN")) {
            QDir().mkpath(QStringLiteral(YTM_GOLDEN_DIR));
            QVERIFY(Got.save(Golden));
            qInfo("golden image written: %s", qPrintable(Golden));
        }
        const QImage Expected(Golden);
        QVERIFY2(!Expected.isNull(), "golden image missing: run with YTM_UPDATE_GOLDEN=1 (docs/TESTING.md)");
        QCOMPARE(Got.size(), Expected.size());
        const auto [Max, BadShare] = Compare(Got, Expected, 24);
        qInfo("golden diff: max channel delta %d, %.4f%% of pixels over 24", Max, BadShare * 100);
        QVERIFY2(BadShare < 0.005, "the card differs from the golden image by more than the tolerance");

        // Save every page next to the chosen file.
        Card->setProperty("pages", QVariantList{QStringList{"page one"}, QStringList{"page two"}});
        QSignalSpy Finished(&R, &ShareCardRenderer::finished);
        R.save(Card, QUrl::fromLocalFile(Dir.filePath("card.png")), 2);
        QTRY_COMPARE_WITH_TIMEOUT(Finished.count(), 1, 10000);
        QVERIFY2(Finished.at(0).at(1).toBool(), qPrintable(Finished.at(0).at(2).toString()));
        QVERIFY(QFile::exists(Dir.filePath("card-page-1.png")));
        QVERIFY(QFile::exists(Dir.filePath("card-page-2.png")));
        QVERIFY(!QFile::exists(Dir.filePath("card.png")));
        QCOMPARE(Card->property("page").toInt(), 0); // restored
        const QImage P1(Dir.filePath("card-page-1.png"));
        const QImage P2(Dir.filePath("card-page-2.png"));
        QVERIFY(P1 != P2);
        // A refused URL writes nothing.
        R.save(Card, QUrl("https://example.com/x.png"), 1);
        QTRY_COMPARE(Finished.count(), 2);
        QVERIFY(!Finished.at(1).at(1).toBool());
        delete Card;
    }

    /**
     * The card's Unrecorded mark (ADR-0178): off, text, icon and both, at every size. Each export
     * is compared with its golden image (YTM_UPDATE_GOLDEN=1 rewrites them, docs/TESTING.md).
     */
    void GoldenMarkVariants() {
        QTemporaryDir Dir;
        QImage Art(256, 256, QImage::Format_RGB32);
        {
            QPainter Paint(&Art);
            QLinearGradient G(0, 0, 256, 256);
            G.setColorAt(0, QColor("#d0507a"));
            G.setColorAt(1, QColor("#2a3a8a"));
            Paint.fillRect(Art.rect(), G);
        }
        const QString ArtPath = Dir.filePath("art.png");
        QVERIFY(Art.save(ArtPath));

        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeViewToRootObject);
        View.setColor(Qt::black);
        QQmlComponent Comp(View.engine());
        Comp.setData(QByteArrayLiteral("import QtQuick\nimport YtmDesktop\nShareCard {}"), QUrl("qrc:/golden-mark.qml"));
        std::unique_ptr<QQuickItem> Card(qobject_cast<QQuickItem*>(Comp.create()));
        QVERIFY2(Card, qPrintable(Comp.errorString()));
        Card->setParentItem(View.contentItem());
        Card->setProperty("lines", QStringList{"We were singing", "under neon rain,", "", "every word", "a little louder"});
        Card->setProperty("fontPx", 26);
        Card->setProperty("title", "Golden Hour Test");
        Card->setProperty("artist", "The Fixtures");
        Card->setProperty("artSource", QUrl::fromLocalFile(ArtPath).toString());
        Card->setProperty("paletteVibrant", QColor("#7a4be0"));
        Card->setProperty("paletteDominant", QColor("#2c2a52"));
        Card->setProperty("paletteDark", QColor("#14121f"));
        View.resize(400, 700);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));

        struct Variant {
            const char* Mark;
            const char* Aspect;
            const char* Template;
            QSize Size;
        };
        const Variant Variants[] = {
            {"off", "4:5", "palette", {1080, 1350}},       {"icon", "1:1", "palette", {1080, 1080}},
            {"both", "1:1", "palette", {1080, 1080}},      {"both", "4:5", "palette", {1080, 1350}},
            {"both", "9:16", "palette", {1080, 1920}},     {"icon", "9:16", "minimal-light", {1080, 1920}},
        };
        ShareCardRenderer R;
        for (const Variant& V : Variants) {
            Card->setProperty("mark", QString::fromLatin1(V.Mark));
            Card->setProperty("aspect", QString::fromLatin1(V.Aspect));
            Card->setProperty("template", QString::fromLatin1(V.Template));
            QTRY_VERIFY(Card->property("artReady").toBool());
            QImage Got;
            bool bDone = false;
            R.Render(Card.get(), [&](QImage I) {
                Got = std::move(I);
                bDone = true;
            });
            QTRY_VERIFY(bDone);
            QCOMPARE(Got.size(), V.Size);
            const QString Name = QStringLiteral("share-card-mark-%1-%2-%3.png")
                                     .arg(QString::fromLatin1(V.Mark), QString::fromLatin1(V.Template), QString::fromLatin1(V.Aspect).replace(':', 'x'));
            const QString Golden = QStringLiteral(YTM_GOLDEN_DIR "/") + Name;
            if (qEnvironmentVariableIsSet("YTM_UPDATE_GOLDEN")) {
                QDir().mkpath(QStringLiteral(YTM_GOLDEN_DIR));
                QVERIFY(Got.save(Golden));
                qInfo("golden image written: %s", qPrintable(Golden));
            }
            const QImage Expected(Golden);
            QVERIFY2(!Expected.isNull(), qPrintable(QStringLiteral("golden image missing: ") + Name + QStringLiteral(" (run with YTM_UPDATE_GOLDEN=1)")));
            QCOMPARE(Got.size(), Expected.size());
            const auto [Max, BadShare] = Compare(Got, Expected, 24);
            qInfo("%s: max channel delta %d, %.4f%% of pixels over 24", qPrintable(Name), Max, BadShare * 100);
            QVERIFY2(BadShare < 0.005, qPrintable(Name + QStringLiteral(" differs from its golden image")));
        }
    }

    /**
     * The story background (ADR-0189): 1:1 and 4:5 cards export as 9:16 images, the card centred
     * on a backdrop in its style. Each export is compared with its golden image; 9:16 stays one
     * layer, the tall layout and story off keep the card's own size.
     */
    void GoldenStoryVariants() {
        QTemporaryDir Dir;
        QImage Art(256, 256, QImage::Format_RGB32);
        {
            QPainter Paint(&Art);
            QLinearGradient G(0, 0, 256, 256);
            G.setColorAt(0, QColor("#d0507a"));
            G.setColorAt(1, QColor("#2a3a8a"));
            Paint.fillRect(Art.rect(), G);
            Paint.fillRect(QRect(64, 64, 128, 128), QColor("#f0c040"));
        }
        const QString ArtPath = Dir.filePath("art.png");
        QVERIFY(Art.save(ArtPath));

        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeViewToRootObject);
        View.setColor(Qt::black);
        QQmlComponent Comp(View.engine());
        Comp.setData(QByteArrayLiteral("import QtQuick\nimport YtmDesktop\nShareCard {}"), QUrl("qrc:/golden-story.qml"));
        std::unique_ptr<QQuickItem> Card(qobject_cast<QQuickItem*>(Comp.create()));
        QVERIFY2(Card, qPrintable(Comp.errorString()));
        Card->setParentItem(View.contentItem());
        Card->setProperty("lines", QStringList{"We were singing", "under neon rain,", "", "every word", "a little louder"});
        Card->setProperty("fontPx", 26);
        Card->setProperty("title", "Golden Hour Test");
        Card->setProperty("artist", "The Fixtures");
        Card->setProperty("artSource", QUrl::fromLocalFile(ArtPath).toString());
        Card->setProperty("paletteVibrant", QColor("#7a4be0"));
        Card->setProperty("paletteDominant", QColor("#2c2a52"));
        Card->setProperty("paletteMuted", QColor("#5a4f78"));
        Card->setProperty("paletteDark", QColor("#14121f"));
        Card->setProperty("solidColor", QColor("#0f4c5c"));
        Card->setProperty("story", true);
        View.resize(400, 700);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));

        struct Variant {
            const char* Template;
            const char* Aspect;
        };
        const Variant Variants[] = {
            {"palette", "1:1"}, {"palette", "4:5"}, {"art", "1:1"}, {"art", "4:5"}, {"mesh", "4:5"}, {"solid", "1:1"}, {"minimal-light", "4:5"},
        };
        const QString ShotDir = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        ShareCardRenderer R;
        const auto Grab = [&](QImage& Out) {
            bool bDone = false;
            R.Render(Card.get(), [&](QImage I) {
                Out = std::move(I);
                bDone = true;
            });
            return QTest::qWaitFor([&] { return bDone; }, 5000);
        };
        for (const Variant& V : Variants) {
            Card->setProperty("template", QString::fromLatin1(V.Template));
            Card->setProperty("aspect", QString::fromLatin1(V.Aspect));
            QVERIFY(Card->property("storyFrame").toBool());
            QTRY_VERIFY(Card->property("artReady").toBool());
            QImage Got;
            QVERIFY(Grab(Got));
            QCOMPARE(Got.size(), QSize(1080, 1920));
            // The corners of the frame are backdrop, never black (the point of the story frame).
            const QColor Corner = Got.pixelColor(4, 4);
            QVERIFY2(Corner.red() + Corner.green() + Corner.blue() > 0, V.Template);
            const QString Name = QStringLiteral("share-card-story-%1-%2.png").arg(QString::fromLatin1(V.Template), QString::fromLatin1(V.Aspect).replace(':', 'x'));
            if (!ShotDir.isEmpty()) {
                QDir().mkpath(ShotDir);
                Got.save(ShotDir + QLatin1Char('/') + Name);
            }
            const QString Golden = QStringLiteral(YTM_GOLDEN_DIR "/") + Name;
            if (qEnvironmentVariableIsSet("YTM_UPDATE_GOLDEN")) {
                QDir().mkpath(QStringLiteral(YTM_GOLDEN_DIR));
                QVERIFY(Got.save(Golden));
                qInfo("golden image written: %s", qPrintable(Golden));
            }
            const QImage Expected(Golden);
            QVERIFY2(!Expected.isNull(), qPrintable(QStringLiteral("golden image missing: ") + Name + QStringLiteral(" (run with YTM_UPDATE_GOLDEN=1)")));
            QCOMPARE(Got.size(), Expected.size());
            const auto [Max, BadShare] = Compare(Got, Expected, 24);
            qInfo("%s: max channel delta %d, %.4f%% of pixels over 24", qPrintable(Name), Max, BadShare * 100);
            QVERIFY2(BadShare < 0.005, qPrintable(Name + QStringLiteral(" differs from its golden image")));
        }

        // 9:16 stays one layer; story off and the tall layout keep the card's own size.
        Card->setProperty("template", QStringLiteral("palette"));
        Card->setProperty("aspect", QStringLiteral("9:16"));
        QVERIFY(!Card->property("storyFrame").toBool());
        QImage Single;
        QVERIFY(Grab(Single));
        QCOMPARE(Single.size(), QSize(1080, 1920));
        Card->setProperty("aspect", QStringLiteral("4:5"));
        Card->setProperty("story", false);
        QImage Own;
        QVERIFY(Grab(Own));
        QCOMPARE(Own.size(), QSize(1080, 1350));
        // (That the single-layer card looks exactly as before is GoldenCardAndMultiPageSave's job: a
        // fresh card there, since text drawn scaled first can anti-alias a little differently here.)
        Card->setProperty("story", true);
        Card->setProperty("tall", true);
        Card->setProperty("tallTextHeight", 700);
        QVERIFY(!Card->property("storyFrame").toBool());
        QImage Tall;
        QVERIFY(Grab(Tall));
        QVERIFY(Tall.height() > 1920);
    }

    /**
     * Screenshots of full-screen lyrics as a card (ADR-0177) in a shell-like scene: the real title
     * bar and Now Playing, a stand-in player bar (the real one needs a track). The view plays the
     * full-screen window at 1280x720 and 1920x1080. Runs only with YTM_SCREENSHOT_DIR set.
     */
    void FullScreenCardScreenshots() {
        const QString Out = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        if (Out.isEmpty()) {
            QSKIP("set YTM_SCREENSHOT_DIR to write screenshots");
        }
        QDir().mkpath(Out);
        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Scene(View.engine());
        Scene.setData(QByteArrayLiteral(R"(
import QtQuick
import YtmDesktop
Rectangle {
    color: Theme.background
    Router { id: r }
    QtObject {
        id: chrome
        property bool maximized: false
        property bool maximizeHovered: false
        property bool maximizePressed: false
        function minimize() {}
        function toggleMaximize() {}
        function close() {}
    }
    TitleBar { id: bar; anchors.left: parent.left; anchors.right: parent.right; router: r; chrome: chrome }
    NowPlaying {
        objectName: "np"
        anchors.left: parent.left; anchors.right: parent.right
        anchors.top: bar.bottom; anchors.bottom: playerStandIn.top
        fullScreenControlsWindow: false
        track: ({ title: "Neon Rain", artistsText: "The Fixtures", thumbnail: "" })
    }
    Rectangle {
        id: playerStandIn
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        height: 84
        color: Theme.surface
        visible: !PlayerUi.lyricsImmersive
        Label { anchors.centerIn: parent; secondary: true; text: "player bar" }
    }
}
)"),
                      QUrl("qrc:/fullscreen-screens.qml"));
        QObject* SceneObject = Scene.create();
        QVERIFY2(SceneObject, qPrintable(Scene.errorString()));
        View.setContent(QUrl("qrc:/fullscreen-screens.qml"), &Scene, SceneObject);
        QQuickItem* Root = View.rootObject();
        QVERIFY(Root);
        QQuickItem* NowPlaying = Root->findChild<QQuickItem*>("np");
        QVERIFY(NowPlaying);
        auto* Model = qvariant_cast<LyricsModel*>(NowPlaying->property("lyricsModel"));
        QVERIFY(Model);
        QObject* Ui = View.engine()->singletonInstance<QObject*>("YtmDesktop", "PlayerUi");
        QVERIFY(Ui);
        QVariantList Lines;
        const char* Words[] = {"Under the neon rain we were singing", "Every word a little louder than before", "Hold the night, it's not over",
                               "Count the lights on the motorway", "Every one a song we never wrote", "And the city hums along",
                               "We were young and the radio was on", "Turn it up, turn it up, turn it up", "Under the neon rain",
                               "We were singing", "Every word a little louder", "Hold the night"};
        qint64 T = 4000;
        int I = 0;
        for (const char* W : Words) {
            Lines << QVariantMap{{"text", QString::fromUtf8(W)}, {"startMs", T}, {"endMs", T + 4000}, {"verse", I++ / 4}};
            T += 4000;
        }
        Model->showDocument({{"synced", true}, {"attribution", "Lyrics: fixture"}, {"lines", Lines}});
        Model->SetPreviewPositionMs(4000 * 3 + 1500);
        Ui->setProperty("nowPlayingTab", 1);

        const auto Shot = [&](const QString& Name, const int WaitMs) {
            QTest::qWait(WaitMs);
            const QImage Image = View.grabWindow();
            QVERIFY(Image.save(QDir(Out).filePath(Name)));
        };
        View.resize(1280, 720);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        Shot(QStringLiteral("np-lyrics-panel-1280.png"), 900);
        Ui->setProperty("lyricsFullScreen", true);
        Shot(QStringLiteral("fs-morph-mid-1280.png"), 110);
        Shot(QStringLiteral("fs-card-1280.png"), 900);
        QQuickItem* Layer = qvariant_cast<QQuickItem*>(NowPlaying->property("fullScreenLayer"));
        QVERIFY(Layer);
        QVERIFY(Ui->property("lyricsImmersive").toBool());
        Layer->setProperty("idleMs", 200);
        QMetaObject::invokeMethod(Layer, "poke");
        Shot(QStringLiteral("fs-card-idle-1280.png"), 900);
        QVERIFY(!Layer->property("controlsShown").toBool());

        View.resize(1920, 1080);
        Layer->setProperty("idleMs", 60000);
        QMetaObject::invokeMethod(Layer, "poke");
        Shot(QStringLiteral("fs-card-1920.png"), 900);
        QQuickItem* CardView = qvariant_cast<QQuickItem*>(Layer->property("lyricsView"));
        QVERIFY(CardView);
        QVERIFY(QMetaObject::invokeMethod(CardView, "startSharing"));
        Model->clickSelect(4, false);
        Shot(QStringLiteral("fs-card-select-1920.png"), 600);
        Ui->setProperty("lyricsShareOpen", true);
        QTRY_VERIFY(qvariant_cast<QQuickItem*>(NowPlaying->property("sharePanel")) != nullptr);
        QQuickItem* Panel = qvariant_cast<QQuickItem*>(NowPlaying->property("sharePanel"));
        Panel->setProperty("mark", "both");
        Shot(QStringLiteral("fs-share-mark-both-1920.png"), 700);
        Ui->setProperty("lyricsShareOpen", false);
        QVERIFY(!CardView->property("selecting").toBool()); // closing the editor ends the share flow

        View.resize(1280, 720);
        Ui->setProperty("lyricsFullScreen", false);
        QTRY_VERIFY_WITH_TIMEOUT(!Layer->isVisible(), 3000); // the exit morph has finished
        Shot(QStringLiteral("np-after-exit-1280.png"), 300);
    }

    /**
     * The background switch (ADR-0189): screenshots of the toggle in Now Playing and in full-screen
     * lyrics at 1280x720 and 1920x1080, and frame captures across a switch in each direction. Each
     * capture is compared with the one before: no single frame may jump (a step bigger than half of
     * the whole change) and none may dip toward black below both ends (a blank frame).
     * Runs only with YTM_SCREENSHOT_DIR set.
     */
    void BackgroundToggleScreenshotsAndFrames() {
        const QString Out = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        if (Out.isEmpty()) {
            QSKIP("set YTM_SCREENSHOT_DIR to write screenshots");
        }
        QDir().mkpath(Out);
        QTemporaryDir Dir;
        QImage Art(256, 256, QImage::Format_RGB32);
        {
            QPainter Paint(&Art);
            QRadialGradient G(90, 80, 220);
            G.setColorAt(0, QColor("#f0a040"));
            G.setColorAt(0.5, QColor("#d0407a"));
            G.setColorAt(1, QColor("#1a3a8a"));
            Paint.fillRect(Art.rect(), G);
        }
        QVERIFY(Art.save(Dir.filePath("art.png")));
        const QString ArtUrl = QUrl::fromLocalFile(Dir.filePath("art.png")).toString();

        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        auto* Settings = View.engine()->singletonInstance<SettingsBridge*>("YtmDesktop", "AppSettings");
        QVERIFY(Settings);
        const QVariant SavedChoice = Settings->value("visualizer.fullscreen_background");
        const QVariant SavedEnabled = Settings->value("visualizer.enabled");
        // Put the settings back however the test ends (a failed check returns early).
        const auto Restore = qScopeGuard([&] {
            Settings->setValue("visualizer.fullscreen_background", SavedChoice);
            Settings->setValue("visualizer.enabled", SavedEnabled);
        });
        Settings->setValue("visualizer.enabled", true);
        Settings->setValue("visualizer.fullscreen_background", "visualizer");
        View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Scene(View.engine());
        Scene.setData(QByteArrayLiteral(R"(
import QtQuick
import YtmDesktop
Rectangle {
    color: Theme.background
    Router { id: r }
    QtObject {
        id: chrome
        property bool maximized: false
        property bool maximizeHovered: false
        property bool maximizePressed: false
        function minimize() {}
        function toggleMaximize() {}
        function close() {}
    }
    TitleBar { id: bar; anchors.left: parent.left; anchors.right: parent.right; router: r; chrome: chrome }
    NowPlaying {
        objectName: "np"
        anchors.left: parent.left; anchors.right: parent.right
        anchors.top: bar.bottom; anchors.bottom: playerStandIn.top
        fullScreenControlsWindow: false
        track: ({ title: "Neon Rain", artistsText: "The Fixtures", thumbnail: "" })
    }
    Rectangle {
        id: playerStandIn
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        height: 84
        color: Theme.surface
        visible: !PlayerUi.lyricsImmersive
        Label { anchors.centerIn: parent; secondary: true; text: "player bar" }
    }
}
)"),
                      QUrl("qrc:/background-toggle-screens.qml"));
        QObject* SceneObject = Scene.create();
        QVERIFY2(SceneObject, qPrintable(Scene.errorString()));
        View.setContent(QUrl("qrc:/background-toggle-screens.qml"), &Scene, SceneObject);
        // Frameless at the screen's corner, so 1920x1080 fits a 1080p screen: a window pushed past
        // the screen edge stops getting frames (its animations stall).
        View.setFlags(Qt::Window | Qt::FramelessWindowHint);
        View.setPosition(0, 0);
        QQuickItem* NowPlaying = View.rootObject()->findChild<QQuickItem*>("np");
        QVERIFY(NowPlaying);
        QObject* Ui = View.engine()->singletonInstance<QObject*>("YtmDesktop", "PlayerUi");
        QVERIFY(Ui);
        auto* Model = qvariant_cast<LyricsModel*>(NowPlaying->property("lyricsModel"));
        QVERIFY(Model);
        QVariantList Lines;
        qint64 T = 4000;
        for (int I = 0; I < 12; ++I) {
            Lines << QVariantMap{{"text", QStringLiteral("Under the neon rain, line %1").arg(I)}, {"startMs", T}, {"endMs", T + 4000}, {"verse", I / 4}};
            T += 4000;
        }
        Model->showDocument({{"synced", true}, {"attribution", "Lyrics: fixture"}, {"lines", Lines}});
        Model->SetPreviewPositionMs(4000 * 3 + 1500);
        Ui->setProperty("nowPlayingTab", 1);
        auto* NpBackground = qvariant_cast<QQuickItem*>(NowPlaying->property("background"));
        QVERIFY(NpBackground);
        NpBackground->setProperty("coverImageSource", ArtUrl);

        const auto Shot = [&](const QString& Name, const int WaitMs) {
            QTest::qWait(WaitMs);
            const QImage Image = View.grabWindow();
            QVERIFY(Image.save(QDir(Out).filePath(Name)));
        };
        // Mean luminance and the mean absolute difference of two frames, on a 160 px wide copy.
        const auto Small = [](const QImage& I) { return I.scaledToWidth(160, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32); };
        const auto Luma = [](const QImage& I) {
            double Sum = 0;
            for (int Y = 0; Y < I.height(); ++Y) {
                for (int X = 0; X < I.width(); ++X) {
                    const QRgb P = I.pixel(X, Y);
                    Sum += 0.2126 * qRed(P) + 0.7152 * qGreen(P) + 0.0722 * qBlue(P);
                }
            }
            return Sum / (I.width() * I.height());
        };
        const auto Diff = [](const QImage& A, const QImage& B) {
            double Sum = 0;
            for (int Y = 0; Y < A.height(); ++Y) {
                for (int X = 0; X < A.width(); ++X) {
                    const QRgb P = A.pixel(X, Y);
                    const QRgb Q = B.pixel(X, Y);
                    Sum += std::abs(qRed(P) - qRed(Q)) + std::abs(qGreen(P) - qGreen(Q)) + std::abs(qBlue(P) - qBlue(Q));
                }
            }
            return Sum / (A.width() * A.height() * 3.0);
        };
        // Captures frames from just before a switch until it has settled, checks them, and logs the numbers.
        // Settled: only the wanted layer is drawn, fully, and nothing fades.
        const auto Settled = [](QQuickItem* Background) {
            const QString Mode = Background->property("mode").toString();
            const double P = Background->property("paletteOpacity").toDouble();
            const double V = Background->property("visualizerOpacity").toDouble();
            const double C = Background->property("coverOpacity").toDouble();
            const double Wanted = Mode == QLatin1String("cover") ? C : Mode == QLatin1String("visualizer") ? V : P;
            return !Background->property("fading").toBool() && Wanted == 1.0 && P + V + C == 1.0;
        };
        const auto CaptureSwitch = [&](QQuickItem* Background, const QString& Choice, const QString& Label) {
            QTRY_VERIFY_WITH_TIMEOUT(Settled(Background), 5000);
            QTest::qWait(200);
            QList<QImage> Frames;
            Frames << Small(View.grabWindow());
            const auto State = [&](const char* When) {
                qInfo("%s %s: mode %s, palette %.2f, visualizer %.2f, cover %.2f, fading %d", qPrintable(Label), When,
                      qPrintable(Background->property("mode").toString()), Background->property("paletteOpacity").toDouble(),
                      Background->property("visualizerOpacity").toDouble(), Background->property("coverOpacity").toDouble(),
                      Background->property("fading").toBool());
            };
            State("before");
            Settings->setValue("visualizer.fullscreen_background", Choice);
            State("after");
            QElapsedTimer Clock;
            Clock.start();
            bool bSawFade = false;
            while (Clock.elapsed() < 2000) {
                QCoreApplication::processEvents(); // image decodes and timers finish between captures
                Frames << Small(View.grabWindow());
                const bool bFading = Background->property("fading").toBool();
                bSawFade = bSawFade || bFading;
                if (bSawFade && !bFading && Clock.elapsed() > 150) {
                    break;
                }
            }
            for (int I = 0; I < 3; ++I) {
                QTest::qWait(16);
                Frames << Small(View.grabWindow());
            }
            QVERIFY2(bSawFade, qPrintable(Label));
            const double Whole = Diff(Frames.first(), Frames.last());
            const double LumaFirst = Luma(Frames.first());
            const double LumaLast = Luma(Frames.last());
            double MaxStep = 0;
            double MinLuma = 1e9;
            for (int I = 1; I < Frames.size(); ++I) {
                MaxStep = std::max(MaxStep, Diff(Frames[I - 1], Frames[I]));
                MinLuma = std::min(MinLuma, Luma(Frames[I]));
            }
            qInfo("%s: %lld frames, whole change %.2f, largest step %.2f (%.0f%%), luma %.1f -> %.1f, lowest %.1f", qPrintable(Label),
                  static_cast<long long>(Frames.size()), Whole, MaxStep, Whole > 0 ? MaxStep / Whole * 100 : 0.0, LumaFirst, LumaLast, MinLuma);
            for (int I = 0; I < Frames.size(); ++I) {
                Frames[I].save(QDir(Out).filePath(QStringLiteral("%1-frame-%2.png").arg(Label).arg(I, 2, 10, QLatin1Char('0'))));
            }
            QVERIFY2(Frames.size() >= 5, qPrintable(Label + QStringLiteral(": too few frames to judge")));
            QVERIFY2(MaxStep <= std::max(2.0, Whole * 0.5), qPrintable(Label + QStringLiteral(": one frame jumped")));
            QVERIFY2(MinLuma >= std::min(LumaFirst, LumaLast) - 3.0, qPrintable(Label + QStringLiteral(": a frame dipped toward black")));
        };

        for (const QSize Size : {QSize(1280, 720), QSize(1920, 1080)}) {
            const QString W = QString::number(Size.width());
            View.resize(Size);
            if (!View.isVisible()) {
                View.show();
                QVERIFY(QTest::qWaitForWindowExposed(&View));
            }
            Settings->setValue("visualizer.fullscreen_background", "visualizer");
            Shot(QStringLiteral("np-toggle-visualizer-%1.png").arg(W), 900);
            Settings->setValue("visualizer.fullscreen_background", "cover");
            Shot(QStringLiteral("np-toggle-cover-%1.png").arg(W), 900);
        }
        // Frame captures in Now Playing, both directions.
        View.resize(1280, 720);
        Settings->setValue("visualizer.fullscreen_background", "visualizer");
        CaptureSwitch(NpBackground, QStringLiteral("cover"), QStringLiteral("np-to-cover"));
        CaptureSwitch(NpBackground, QStringLiteral("visualizer"), QStringLiteral("np-to-visualizer"));

        // Full-screen lyrics: the toggle sits in the compact player.
        Ui->setProperty("lyricsFullScreen", true);
        QTRY_VERIFY(qvariant_cast<QQuickItem*>(NowPlaying->property("fullScreenLayer")) != nullptr);
        QQuickItem* Layer = qvariant_cast<QQuickItem*>(NowPlaying->property("fullScreenLayer"));
        Layer->setProperty("idleMs", 600000);
        auto* FsBackground = qvariant_cast<QQuickItem*>(Layer->property("background"));
        QVERIFY(FsBackground);
        FsBackground->setProperty("coverImageSource", ArtUrl);
        QTRY_VERIFY2_WITH_TIMEOUT(Layer->property("covering").toBool(), qPrintable(QStringLiteral("progress %1 open %2").arg(Layer->property("progress").toDouble()).arg(Layer->property("open").toBool())), 3000);
        for (const QSize Size : {QSize(1280, 720), QSize(1920, 1080)}) {
            const QString W = QString::number(Size.width());
            View.resize(Size);
            QMetaObject::invokeMethod(Layer, "poke");
            Settings->setValue("visualizer.fullscreen_background", "visualizer");
            Shot(QStringLiteral("fs-toggle-visualizer-%1.png").arg(W), 900);
            Settings->setValue("visualizer.fullscreen_background", "cover");
            Shot(QStringLiteral("fs-toggle-cover-%1.png").arg(W), 900);
        }
        View.resize(1280, 720);
        QMetaObject::invokeMethod(Layer, "poke");
        Settings->setValue("visualizer.fullscreen_background", "visualizer");
        CaptureSwitch(FsBackground, QStringLiteral("cover"), QStringLiteral("fs-to-cover"));
        CaptureSwitch(FsBackground, QStringLiteral("visualizer"), QStringLiteral("fs-to-visualizer"));
        Ui->setProperty("lyricsFullScreen", false);
        QTRY_VERIFY_WITH_TIMEOUT(!Layer->isVisible(), 3000);
    }

    /**
     * Screenshots and frame timing of the real view with a fake synced document (no engine).
     * Runs only with YTM_SCREENSHOT_DIR set (writes PNGs there; keep it under the gitignored local/).
     */
    void ScreenshotsAndFrameTiming() {
        const QString Out = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        if (Out.isEmpty()) {
            QSKIP("set YTM_SCREENSHOT_DIR to write screenshots");
        }
        QDir().mkpath(Out);
        QTemporaryDir Dir;
        QImage Art(256, 256, QImage::Format_RGB32);
        {
            QPainter Paint(&Art);
            QRadialGradient G(90, 80, 220);
            G.setColorAt(0, QColor("#e0607a"));
            G.setColorAt(0.6, QColor("#5a3ab0"));
            G.setColorAt(1, QColor("#101830"));
            Paint.fillRect(Art.rect(), G);
        }
        QVERIFY(Art.save(Dir.filePath("art.png")));

        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Scene(View.engine());
        Scene.setData(QByteArrayLiteral(R"(
import QtQuick
import YtmDesktop
Rectangle {
    color: Theme.background
    QtObject { id: pal; objectName: "pal"; property bool ready: true; property color dark: "#1b1630"; property color vibrant: "#7a4be0"; property color muted: "#4b4466"; property color dominant: "#2c2a52" }
    LyricsModel { id: m; objectName: "model" }
    LyricsView { id: v; objectName: "view"; anchors.fill: parent; lyrics: m; paletteSource: pal; fullScreen: parent.width > 900 }
    Loader {
        objectName: "panel"
        anchors.fill: parent
        active: false
        sourceComponent: SharePanel {
            lines: m.selectedLines
            title: "Neon Rain"; artist: "The Fixtures"
            artSource: "ART"
            paletteDark: pal.dark; paletteVibrant: pal.vibrant; paletteMuted: pal.muted; paletteDominant: pal.dominant
        }
    }
})").replace("ART", QUrl::fromLocalFile(Dir.filePath("art.png")).toString().toUtf8()), QUrl("qrc:/screens.qml"));
        QObject* SceneObject = Scene.create();
        QVERIFY2(SceneObject, qPrintable(Scene.errorString()));
        View.setContent(QUrl("qrc:/screens.qml"), &Scene, SceneObject);
        QQuickItem* Root = View.rootObject();
        QVERIFY2(Root, "scene failed to load");
        auto* Model = Root->findChild<LyricsModel*>("model");
        QVERIFY(Model);
        QVariantList Lines;
        const char* Words[] = {"Under the neon rain we were singing", "Every word a little louder than before", "", "Hold the night, it's not over",
                               "Count the lights on the motorway", "Every one a song we never wrote", "Hold the night, it's not over",
                               "And the city hums along", "", "We were young and the radio was on", "Turn it up, turn it up, turn it up"};
        qint64 T = 4000;
        int Verse = 0;
        for (const char* W : Words) {
            const QString Text = QString::fromUtf8(W);
            if (Text.isEmpty()) {
                Lines << QVariantMap{{"text", ""}, {"startMs", T}, {"endMs", T + 6000}, {"verse", Verse}};
                T += 6000;
                ++Verse;
                continue;
            }
            QVariantList WordList;
            qint64 WT = T;
            for (const QString& Piece : Text.split(' ')) {
                WordList << QVariantMap{{"text", Piece + " "}, {"startMs", WT}, {"endMs", WT + 450}};
                WT += 450;
            }
            Lines << QVariantMap{{"text", Text}, {"startMs", T}, {"endMs", WT}, {"verse", Verse}, {"words", WordList}};
            T = WT + 200;
        }
        QVERIFY(QMetaObject::invokeMethod(Model, "showDocument", Q_ARG(QVariantMap, (QVariantMap{{"synced", true}, {"attribution", "Lyrics: LRCLIB (fixture)"}, {"lines", Lines}}))));
        const auto Shot = [&](const QString& Name) {
            QTest::qWait(700); // let the scroll and fades settle
            const QImage Image = View.grabWindow();
            QVERIFY(Image.save(QDir(Out).filePath(Name)));
        };
        const qint64 Line1 = Lines[1].toMap().value("startMs").toLongLong();

        View.resize(1280, 800);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        Model->SetPreviewPositionMs(Line1 + 1500); // mid-line karaoke wipe
        Shot(QStringLiteral("lyrics-fullscreen-synced.png"));
        Model->SetPreviewPositionMs(Lines[2].toMap().value("startMs").toLongLong() + 3500); // instrumental gap
        Shot(QStringLiteral("lyrics-fullscreen-gap.png"));

        View.resize(520, 760);
        Model->SetPreviewPositionMs(Lines[4].toMap().value("startMs").toLongLong() + 900);
        Shot(QStringLiteral("lyrics-panel-synced.png"));

        // Share mode: a verse selected.
        QQuickItem* LyricsViewItem = Root->findChild<QQuickItem*>("view");
        QVERIFY(QMetaObject::invokeMethod(LyricsViewItem, "startSharing"));
        Model->selectVerse(4);
        Shot(QStringLiteral("lyrics-panel-select.png"));

        View.resize(1280, 800);
        auto* PanelLoader = Root->findChild<QQuickItem*>("panel");
        PanelLoader->setProperty("active", true);
        QQuickItem* Panel = qvariant_cast<QQuickItem*>(PanelLoader->property("item"));
        QVERIFY(Panel);
        Panel->setProperty("aspect", "9:16");
        QTRY_VERIFY(qvariant_cast<QQuickItem*>(Panel->property("card")) != nullptr);
        QTRY_VERIFY(qvariant_cast<QQuickItem*>(Panel->property("card"))->property("artReady").toBool());
        QTest::qWait(500);
        Shot(QStringLiteral("share-art-9x16.png"));
        Panel->setProperty("template", "mesh");
        Panel->setProperty("aspect", "4:5");
        Shot(QStringLiteral("share-mesh-4x5.png"));
        Panel->setProperty("template", "minimal-light");
        Panel->setProperty("aspect", "1:1");
        Shot(QStringLiteral("share-minimal-light-1x1.png"));
        Model->selectAll();
        Panel->setProperty("template", "solid");
        Shot(QStringLiteral("share-solid-overflow-pages.png"));
        PanelLoader->setProperty("active", false);
        QVERIFY(QMetaObject::invokeMethod(LyricsViewItem, "stopSharing"));

        Model->showDocument(QVariantMap{{"synced", false}, {"attribution", "Source: fixture"},
                                        {"lines", QVariantList{QVariantMap{{"text", "Plain lyrics have no timing"}}, QVariantMap{{"text", "so they are a plain list"}},
                                                               QVariantMap{{"text", "you can still share them"}, {"verse", 1}}}}});
        Shot(QStringLiteral("lyrics-fullscreen-unsynced.png"));

        // Frame timing: the real clock path (interpolation + Locate per frame) while "playing".
        {
            // A new document: model reset, delegates built, first frame drawn (once per track).
            QElapsedTimer Load;
            bool bSwapped = false;
            const auto Conn = connect(&View, &QQuickWindow::frameSwapped, this, [&] { bSwapped = true; });
            Load.start();
            QVariantList Song; // a 66-line song: the fixture six times
            for (int I = 0; I < 6; ++I) {
                for (const QVariant& L : Lines) {
                    QVariantMap M = L.toMap();
                    M["startMs"] = M["startMs"].toLongLong() + I * 60000;
                    M["endMs"] = M["endMs"].toLongLong() + I * 60000;
                    M["verse"] = M["verse"].toInt() + I * 3;
                    Song << M;
                }
            }
            Model->showDocument(QVariantMap{{"synced", true}, {"lines", Song}});
            const qint64 ModelMs = Load.elapsed();
            QTRY_VERIFY(bSwapped);
            disconnect(Conn);
            qInfo("document load: model %lld ms, to the first frame %lld ms (%lld lines)", static_cast<long long>(ModelMs),
                  static_cast<long long>(Load.elapsed()), static_cast<long long>(Model->rowCount()));
        }
        auto Clock = std::make_shared<QElapsedTimer>();
        Clock->start();
        LyricsBackend B = MakeEngineLyricsBackend(nullptr);
        B.Clock = [Clock, Line1] { return Line1 + Clock->elapsed(); };
        Model->SetBackend(B);
        Model->SetPreviewPositionMs(-1);
        Model->SetPlaying(true);
        const auto Measure = [&](const char* Label) {
            QList<qint64> Intervals;
            QElapsedTimer Frame;
            Frame.start();
            qint64 Last = 0;
            const auto Conn = connect(&View, &QQuickWindow::frameSwapped, this, [&] {
                const qint64 Now = Frame.nsecsElapsed();
                if (Last != 0) {
                    Intervals << (Now - Last);
                }
                Last = Now;
            });
            QTest::qWait(4000);
            disconnect(Conn);
            if (Intervals.size() < 2) {
                qInfo("%s: %lld frames (nothing animating)", Label, static_cast<long long>(Intervals.size()));
                return;
            }
            std::sort(Intervals.begin(), Intervals.end());
            double Sum = 0;
            for (const qint64 I : Intervals) {
                Sum += static_cast<double>(I);
            }
            const auto Ms = [](const double Ns) { return Ns / 1e6; };
            const qsizetype Long = std::count_if(Intervals.begin(), Intervals.end(), [](const qint64 I) { return I > 25'000'000; });
            qInfo("%s: %lld frames in 4 s, mean %.2f ms, p50 %.2f ms, p99 %.2f ms, max %.2f ms, over 25 ms: %lld", Label,
                  static_cast<long long>(Intervals.size()), Ms(Sum / Intervals.size()), Ms(static_cast<double>(Intervals[Intervals.size() / 2])),
                  Ms(static_cast<double>(Intervals[(Intervals.size() * 99) / 100])), Ms(static_cast<double>(Intervals.last())), static_cast<long long>(Long));
        };
        Measure("playing, animated background");
        LyricsViewItem->setProperty("showBackdrop", false);
        Measure("playing, no background");
        LyricsViewItem->setProperty("showBackdrop", true);
        Model->SetPlaying(false);
        Measure("paused, animated background");
        Model->SetPlaying(false);
    }

    void TickCostPerFrame() {
        FakeBackend F;
        LyricsBackend B = F.Make();
        B.Locate = &FakeLocate; // no call log in the measurement
        LyricsModel M(B);
        Lyrics::Document D;
        D.bSynced = true;
        for (int I = 0; I < 120; ++I) {
            D.Lines.push_back({I * 2000, I * 2000 + 2000, "a line of eight or so words for the fill", {}, I / 6});
        }
        M.ApplyDocument(D);
        M.SetPlaying(true);
        constexpr int Frames = 20000;
        QElapsedTimer T;
        T.start();
        for (int I = 0; I < Frames; ++I) {
            F.ClockMs = I * 16;
            M.tick();
        }
        const double Us = static_cast<double>(T.nsecsElapsed()) / 1000.0 / Frames;
        qInfo("LyricsModel::tick: %.2f us per frame (120 lines, linear test Locate)", Us);
        QVERIFY(Us < 200.0);
    }
};

QTEST_MAIN(LyricsTests)
#include "LyricsTests.moc"
