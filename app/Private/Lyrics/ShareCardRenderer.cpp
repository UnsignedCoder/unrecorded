#include "app/Public/Lyrics/ShareCardRenderer.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QMimeData>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Lyrics/ShareSheet.h"

namespace unsignedhx {

namespace {
    /** A grab that hasn't come back in this long (window hidden or minimised) fails instead of hanging. */
    constexpr int GrabTimeoutMs = 5000;
    /** At most this many pages per save (a whole song at the minimum size is far fewer). */
    constexpr int MaxPages = 64;

    /** Wrapped rows of each line at Font and Width (a blank line is one row). */
    QList<int> RowsPerLine(const QStringList& Lines, const QFont& Font, const qreal Width) {
        QList<int> Rows;
        Rows.reserve(Lines.size());
        QTextOption Option;
        Option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere); // QML Text.Wrap
        for (const QString& Line : Lines) {
            if (Line.trimmed().isEmpty()) {
                Rows << 1;
                continue;
            }
            QTextLayout Layout(Line, Font);
            Layout.setTextOption(Option);
            Layout.beginLayout();
            int N = 0;
            for (QTextLine Row = Layout.createLine(); Row.isValid(); Row = Layout.createLine()) {
                Row.setLineWidth(Width);
                ++N;
            }
            Layout.endLayout();
            Rows << std::max(1, N);
        }
        return Rows;
    }

    /** Font at a pixel size. */
    QFont CardFont(const QString& Family, const int Weight, const qreal Px) {
        QFont F(Family);
        F.setPixelSize(std::max(1, static_cast<int>(std::lround(Px))));
        F.setWeight(static_cast<QFont::Weight>(std::clamp(Weight, 100, 900)));
        return F;
    }

    /** Height of one row at a font (ShareCard.qml: proportional line height). */
    qreal RowHeight(const QFont& Font) {
        return QFontMetricsF(Font).height() * ShareCardRenderer::LineHeight;
    }

    /** Sum of a row list. */
    int Total(const QList<int>& Rows) {
        int Sum = 0;
        for (const int R : Rows) {
            Sum += R;
        }
        return Sum;
    }
} // namespace

ShareCardRenderer::ShareCardRenderer(QObject* Parent) : QObject(Parent) {}

ShareCardRenderer::~ShareCardRenderer() = default;

void ShareCardRenderer::SetScale(const qreal Value) {
    const qreal Clamped = std::clamp<qreal>(Value, 1.0, 4.0);
    if (qFuzzyCompare(Clamped, Scale)) {
        return;
    }
    Scale = Clamped;
    emit scaleChanged();
}

QVariantMap ShareCardRenderer::fitLyrics(const QStringList& Lines, const qreal Width, const qreal Height, const QString& Family, const int Weight,
                                         const qreal MaxPx, const qreal MinPx) const {
    const qreal Min = std::max<qreal>(6.0, MinPx);
    const qreal Max = std::max(Min, MaxPx);
    QVariantMap Out{{QStringLiteral("pixelSize"), Min}, {QStringLiteral("fits"), true}, {QStringLiteral("tallHeight"), 0.0},
                    {QStringLiteral("pages"), QVariantList{}}, {QStringLiteral("lineHeight"), LineHeight}};
    if (Lines.isEmpty() || Width <= 0 || Height <= 0) {
        Out[QStringLiteral("pixelSize")] = Max;
        return Out;
    }
    const qreal Budget = Height * FitMargin;
    const auto HeightAt = [&](const qreal Px) {
        const QFont F = CardFont(Family, Weight, Px);
        return Total(RowsPerLine(Lines, F, Width)) * RowHeight(F);
    };
    // Largest integer size that fits: the height only grows with the size, so bisect.
    int Lo = static_cast<int>(std::ceil(Min));
    int Hi = static_cast<int>(std::floor(Max));
    if (HeightAt(Lo) > Budget) {
        // Even the readability floor overflows: report both ways out.
        const QFont F = CardFont(Family, Weight, Lo);
        const QList<int> Rows = RowsPerLine(Lines, F, Width);
        const qreal Row = RowHeight(F);
        Out[QStringLiteral("fits")] = false;
        Out[QStringLiteral("pixelSize")] = Lo;
        Out[QStringLiteral("tallHeight")] = Total(Rows) * Row;
        // Pages: whole verses where they fit, a verse longer than a page is split by lines.
        const int Capacity = std::max(1, static_cast<int>(std::floor(Budget / Row)));
        QVariantList Pages;
        QStringList Page;
        int Used = 0;
        const auto Flush = [&] {
            while (!Page.isEmpty() && Page.last().trimmed().isEmpty()) {
                Page.removeLast();
            }
            if (!Page.isEmpty()) {
                Pages << Page;
            }
            Page.clear();
            Used = 0;
        };
        qsizetype I = 0;
        while (I < Lines.size() && Pages.size() < MaxPages) {
            // The next verse: lines up to the next blank one.
            qsizetype End = I;
            int VerseRows = 0;
            while (End < Lines.size() && !Lines[End].trimmed().isEmpty()) {
                VerseRows += Rows[End];
                ++End;
            }
            const int Gap = Page.isEmpty() ? 0 : 1;
            if (Used + Gap + VerseRows <= Capacity) {
                if (Gap) {
                    Page << QString();
                }
                for (qsizetype K = I; K < End; ++K) {
                    Page << Lines[K];
                }
                Used += Gap + VerseRows;
            } else if (VerseRows <= Capacity) {
                Flush();
                continue; // the verse starts the next page
            } else {
                // Longer than a page: fill line by line.
                for (qsizetype K = I; K < End; ++K) {
                    const int Need = (Page.isEmpty() ? 0 : (K == I ? 1 : 0)) + Rows[K];
                    if (Used + Need > Capacity && !Page.isEmpty()) {
                        Flush();
                    }
                    if (K == I && !Page.isEmpty()) {
                        Page << QString();
                        ++Used;
                    }
                    Page << Lines[K];
                    Used += Rows[K];
                }
            }
            I = End;
            while (I < Lines.size() && Lines[I].trimmed().isEmpty()) {
                ++I; // the verse gap (the next verse adds its own)
            }
        }
        Flush();
        Out[QStringLiteral("pages")] = Pages;
        return Out;
    }
    while (Lo < Hi) {
        const int Mid = (Lo + Hi + 1) / 2;
        if (HeightAt(Mid) <= Budget) {
            Lo = Mid;
        } else {
            Hi = Mid - 1;
        }
    }
    Out[QStringLiteral("pixelSize")] = Lo;
    Out[QStringLiteral("tallHeight")] = HeightAt(std::ceil(Min));
    Out[QStringLiteral("pages")] = QVariantList{Lines};
    return Out;
}

void ShareCardRenderer::save(QQuickItem* Card, const QUrl& File, const int PageCount) {
    if (!Begin()) {
        return;
    }
    const QString Path = SavePathFor(File);
    if (Path.isEmpty()) {
        End(QStringLiteral("save"), false, tr("Pick a .png file on this computer"));
        return;
    }
    RenderPages(Card, std::clamp(PageCount, 1, MaxPages), [this, Self = QPointer<QObject>(this), Path](QList<QImage> Images) {
        if (Images.isEmpty() || std::any_of(Images.begin(), Images.end(), [](const QImage& I) { return I.isNull(); })) {
            End(QStringLiteral("save"), false, tr("Couldn't render the card"));
            return;
        }
        QThreadPool::globalInstance()->start([this, Self, Path, Images = std::move(Images)] {
            // Encoding a 1080 × 1920 PNG takes tens of ms: never on the GUI thread.
            QString Error;
            QString Written;
            for (qsizetype I = 0; I < Images.size(); ++I) {
                const QString Target = Images.size() == 1 ? Path : UniquePath(PagePath(Path, static_cast<int>(I)));
                QSaveFile Out(Target);
                if (!Out.open(QIODevice::WriteOnly) || !Images[I].save(&Out, "PNG") || !Out.commit()) {
                    Error = Out.errorString();
                    break;
                }
                Written = QFileInfo(Target).fileName();
            }
            const auto Count = Images.size();
            PostToGui(Self, [this, Error, Written, Count] {
                if (!Error.isEmpty()) {
                    End(QStringLiteral("save"), false, tr("Couldn't save: %1").arg(Error));
                } else if (Count == 1) {
                    End(QStringLiteral("save"), true, tr("Saved %1").arg(Written));
                } else {
                    End(QStringLiteral("save"), true, tr("Saved %1 images").arg(Count));
                }
            });
        });
    });
}

QUrl ShareCardRenderer::suggestedSaveUrl(const QString& Title) const {
    const QString Folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    return QUrl::fromLocalFile(QDir(Folder).filePath(ShareFileName(Title)));
}

void ShareCardRenderer::copy(QQuickItem* Card, const QString& Title, const QString& Artist) {
    if (!Begin()) {
        return;
    }
    Render(Card, [this, Title = Title.left(300), Artist = Artist.left(300)](QImage Image) {
        if (Image.isNull()) {
            End(QStringLiteral("copy"), false, tr("Couldn't render the card"));
            return;
        }
        auto* Mime = new QMimeData;
        Mime->setImageData(Image);
        Mime->setText(Artist.isEmpty() ? Title : Title + QStringLiteral(" · ") + Artist);
        QGuiApplication::clipboard()->setMimeData(Mime); // the clipboard owns it
        End(QStringLiteral("copy"), true, tr("Image copied"));
    });
}

void ShareCardRenderer::share(QQuickItem* Card, const QString& Title, const QString& Artist) {
    if (!Begin()) {
        return;
    }
    QPointer<QQuickItem> Item(Card);
    Render(Card, [this, Self = QPointer<QObject>(this), Item, Title = Title.left(300), Artist = Artist.left(300)](QImage Image) {
        if (Image.isNull() || !Item || !Item->window()) {
            End(QStringLiteral("share"), false, tr("Couldn't render the card"));
            return;
        }
        const std::uintptr_t Window = static_cast<std::uintptr_t>(Item->window()->winId());
        QThreadPool::globalInstance()->start([this, Self, Window, Image, Title, Artist] {
            QByteArray Png;
            QBuffer Buffer(&Png);
            Buffer.open(QIODevice::WriteOnly);
            const bool bEncoded = Image.save(&Buffer, "PNG");
            PostToGui(Self, [this, Window, bEncoded, Png, Title, Artist] {
                if (!bEncoded) {
                    End(QStringLiteral("share"), false, tr("Couldn't render the card"));
                    return;
                }
                SharePayload Payload;
                Payload.Png.assign(Png.begin(), Png.end());
                Payload.Title = Title.toStdWString();
                Payload.Description = Artist.toStdWString();
                Payload.FileName = ShareFileName(Title).toStdWString();
                std::string Error;
                if (!ShowShareSheet(Window, std::move(Payload), Error)) {
                    End(QStringLiteral("share"), false, Q(Error));
                    return;
                }
                End(QStringLiteral("share"), true, QString());
            });
        });
    });
}

void ShareCardRenderer::Render(QQuickItem* Card, std::function<void(QImage)> Done) {
    if (!Card || !Card->window() || Card->width() <= 0 || Card->height() <= 0) {
        Done({});
        return;
    }
    const QSize Target(static_cast<int>(std::ceil(Card->width() * Scale)), static_cast<int>(std::ceil(Card->height() * Scale)));
    const QSharedPointer<QQuickItemGrabResult> Grab = Card->grabToImage(Target);
    if (!Grab) {
        Done({});
        return;
    }
    // Exactly one of "ready" and the timeout answers.
    auto Pending = std::make_shared<std::function<void(QImage)>>(std::move(Done));
    connect(Grab.data(), &QQuickItemGrabResult::ready, this, [Grab, Pending] {
        if (*Pending) {
            auto Call = std::move(*Pending);
            *Pending = nullptr;
            Call(Grab->image());
        }
    });
    QTimer::singleShot(GrabTimeoutMs, this, [Pending] {
        if (*Pending) {
            auto Call = std::move(*Pending);
            *Pending = nullptr;
            Call({});
        }
    });
}

void ShareCardRenderer::RenderPages(QQuickItem* Card, const int Count, std::function<void(QList<QImage>)> Done) {
    const QVariant Original = Card && Count > 1 ? Card->property("page") : QVariant();
    RenderNext(QPointer<QQuickItem>(Card), 0, std::max(1, Count), Original, {}, std::move(Done));
}

void ShareCardRenderer::RenderNext(QPointer<QQuickItem> Card, const int Index, const int Count, QVariant OriginalPage, QList<QImage> Out,
                                   std::function<void(QList<QImage>)> Done) {
    if (Index >= Count || !Card) {
        if (Card && OriginalPage.isValid()) {
            Card->setProperty("page", OriginalPage);
        }
        if (!Card && Index < Count) {
            Out.clear(); // the card went away mid-way: fail the whole save
        }
        Done(std::move(Out));
        return;
    }
    if (Count > 1) {
        Card->setProperty("page", Index);
    }
    Render(Card, [this, Card, Index, Count, OriginalPage, Out = std::move(Out), Done = std::move(Done)](QImage Image) mutable {
        Out << Image;
        if (Image.isNull()) {
            RenderNext(Card, Count, Count, OriginalPage, std::move(Out), std::move(Done));
            return;
        }
        RenderNext(Card, Index + 1, Count, OriginalPage, std::move(Out), std::move(Done));
    });
}

QString ShareCardRenderer::SavePathFor(const QUrl& File) {
    if (!File.isValid() || !File.isLocalFile()) {
        return {};
    }
    QString Path = QDir::cleanPath(File.toLocalFile());
    if (Path.isEmpty() || !QDir::isAbsolutePath(Path)) {
        return {};
    }
    // An alternate data stream ("x.png:hidden") would hide the bytes from Explorer.
    const qsizetype Colon = Path.indexOf(QLatin1Char(':'), 2);
    if (Colon >= 0) {
        return {};
    }
    if (!Path.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) {
        Path += QStringLiteral(".png");
    }
    return Path;
}

QString ShareCardRenderer::PagePath(const QString& Base, const int Index) {
    const QFileInfo Info(Base);
    return Info.dir().filePath(QStringLiteral("%1-page-%2.png").arg(Info.completeBaseName()).arg(Index + 1));
}

QString ShareCardRenderer::UniquePath(const QString& Path) {
    if (!QFileInfo::exists(Path)) {
        return Path;
    }
    const QFileInfo Info(Path);
    for (int N = 2; N < 1000; ++N) {
        const QString Candidate = Info.dir().filePath(QStringLiteral("%1 (%2).png").arg(Info.completeBaseName()).arg(N));
        if (!QFileInfo::exists(Candidate)) {
            return Candidate;
        }
    }
    return Info.dir().filePath(QStringLiteral("%1 (%2).png").arg(Info.completeBaseName()).arg(QDateTime::currentMSecsSinceEpoch()));
}

QString ShareCardRenderer::ShareFileName(const QString& Title) {
    static const QRegularExpression Forbidden(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]"));
    QString Name = Title.left(80);
    Name.replace(Forbidden, QStringLiteral(" "));
    Name = Name.simplified();
    while (Name.endsWith(QLatin1Char('.'))) {
        Name.chop(1);
    }
    return (Name.isEmpty() ? QStringLiteral("Lyrics") : Name + QStringLiteral(" lyrics")) + QStringLiteral(".png");
}

bool ShareCardRenderer::Begin() {
    if (bBusy) {
        return false;
    }
    bBusy = true;
    emit busyChanged();
    return true;
}

void ShareCardRenderer::End(const QString& Action, const bool bOk, const QString& Message) {
    bBusy = false;
    emit busyChanged();
    emit finished(Action, bOk, Message);
}

} // namespace unsignedhx
