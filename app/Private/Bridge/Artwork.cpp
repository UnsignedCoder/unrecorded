#include "app/Public/Bridge/Artwork.h"

#include <array>
#include <cmath>
#include <memory>
#include <mutex>

#include <QBuffer>
#include <QCache>
#include <QImageReader>
#include <QUrl>

#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx {

namespace {
    const QColor FallbackDominant(0x30, 0x30, 0x30);
    const QColor FallbackVibrant(0xff, 0x4e, 0x45);
    const QColor FallbackMuted(0x8b, 0x8b, 0x8b);
    const QColor FallbackDark(0x14, 0x14, 0x14);

    double Channel(const double C) {
        return C <= 0.04045 ? C / 12.92 : std::pow((C + 0.055) / 1.055, 2.4);
    }
} // namespace

double RelativeLuminance(const QColor& Colour) {
    return 0.2126 * Channel(Colour.redF()) + 0.7152 * Channel(Colour.greenF()) + 0.0722 * Channel(Colour.blueF());
}

ArtPalette ExtractPalette(const QImage& Image) {
    if (Image.isNull()) {
        return {FallbackDominant, FallbackVibrant, FallbackMuted, FallbackDark, false};
    }
    const QImage Small = Image.convertToFormat(QImage::Format_RGB32).scaled(48, 48, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    // 4 bits per channel: 4096 buckets, each with a population and a colour sum.
    struct Bucket {
        int Count = 0;
        long long R = 0, G = 0, B = 0;
    };
    std::array<Bucket, 4096> Buckets{};
    for (int Y = 0; Y < Small.height(); ++Y) {
        const auto* Line = reinterpret_cast<const QRgb*>(Small.constScanLine(Y));
        for (int X = 0; X < Small.width(); ++X) {
            const QRgb P = Line[X];
            Bucket& Slot = Buckets[static_cast<std::size_t>(((qRed(P) >> 4) << 8) | ((qGreen(P) >> 4) << 4) | (qBlue(P) >> 4))];
            ++Slot.Count;
            Slot.R += qRed(P);
            Slot.G += qGreen(P);
            Slot.B += qBlue(P);
        }
    }
    const int Total = Small.width() * Small.height();
    const auto Average = [](const Bucket& B) {
        return QColor(static_cast<int>(B.R / B.Count), static_cast<int>(B.G / B.Count), static_cast<int>(B.B / B.Count));
    };

    const Bucket* Dominant = nullptr;
    const Bucket* Vibrant = nullptr;
    const Bucket* Muted = nullptr;
    double BestVibrant = 0.0;
    double BestMuted = 0.0;
    for (const Bucket& B : Buckets) {
        if (B.Count == 0) {
            continue;
        }
        if (!Dominant || B.Count > Dominant->Count) {
            Dominant = &B;
        }
        const QColor C = Average(B);
        const double S = C.hsvSaturationF();
        const double V = C.valueF();
        const double Share = static_cast<double>(B.Count) / Total;
        if (Share < 0.005) {
            continue; // a few stray pixels are noise, not a colour of the artwork
        }
        // Vibrant: saturated and mid-bright; population matters but saturation matters more.
        if (S > 0.35 && V > 0.3) { // near-whites already fail the saturation test
            const double Score = S * S * V * std::sqrt(Share);
            if (Score > BestVibrant) {
                BestVibrant = Score;
                Vibrant = &B;
            }
        }
        if (S < 0.35 && V > 0.25 && V < 0.85) {
            const double Score = (1.0 - S) * std::sqrt(Share);
            if (Score > BestMuted) {
                BestMuted = Score;
                Muted = &B;
            }
        }
    }
    ArtPalette Out;
    Out.bValid = Dominant != nullptr;
    Out.Dominant = Dominant ? Average(*Dominant) : FallbackDominant;
    Out.Vibrant = Vibrant ? Average(*Vibrant) : Out.Dominant.lighter(130);
    Out.Muted = Muted ? Average(*Muted) : FallbackMuted;
    // Dark: keep the hue, lower the value until white text reaches ~7:1 (WCAG AAA).
    QColor Dark = Out.Dominant.toHsv();
    for (int I = 0; I < 40 && (1.05 / (RelativeLuminance(Dark) + 0.05)) < 7.0; ++I) {
        Dark = QColor::fromHsvF(Dark.hsvHueF() < 0 ? 0 : Dark.hsvHueF(), Dark.hsvSaturationF(), Dark.valueF() * 0.9);
    }
    Out.Dark = Dark.toRgb();
    return Out;
}

QByteArray SniffArtworkFormat(const QByteArray& Bytes) {
    if (Bytes.startsWith(QByteArrayView("\x89PNG\r\n\x1a\n", 8))) {
        return QByteArrayLiteral("png");
    }
    if (Bytes.startsWith(QByteArrayView("\xff\xd8\xff", 3))) {
        return QByteArrayLiteral("jpeg");
    }
    if (Bytes.size() >= 12 && Bytes.startsWith("RIFF") && Bytes.mid(8, 4) == "WEBP") {
        return QByteArrayLiteral("webp");
    }
    return {};
}

QImage DecodeImage(const QByteArray& Bytes, const QSize& RequestedSize) {
    // Our own magic-byte sniff picks the decoder: Qt's probing would run every installed
    // plugin's canRead() (tga, tiff, ico, svg, ...) on network bytes, and those are exactly the
    // decoders with the worst CVE history. Only jpeg/png/webp ever see artwork.
    const QByteArray Format = SniffArtworkFormat(Bytes);
    if (Format.isEmpty()) {
        return {};
    }
    static const QList<QByteArray> Installed = QImageReader::supportedImageFormats();
    if (!Installed.contains(Format)) {
        return {};
    }
    QBuffer Buffer;
    Buffer.setData(Bytes);
    if (!Buffer.open(QIODevice::ReadOnly)) {
        return {};
    }
    QImageReader Reader(&Buffer, Format);
    Reader.setAutoDetectImageFormat(false); // no fallback to content probing if the named decoder refuses
    Reader.setDecideFormatFromContent(false);
    Reader.setAllocationLimit(64); // MB of decoded data: a "decompression bomb" fails instead of eating memory
    const QSize Size = Reader.size();
    if (!Size.isValid() || Size.width() > 4096 || Size.height() > 4096) {
        return {};
    }
    if (RequestedSize.isValid() && !RequestedSize.isEmpty()) {
        Reader.setScaledSize(Size.scaled(RequestedSize, Qt::KeepAspectRatio));
    }
    QImage Image;
    if (!Reader.read(&Image)) {
        return {};
    }
    return Image;
}

// --- ThumbnailImageProvider ---

namespace {
    /** One in-flight artwork request. finished() may be emitted from any thread. */
    /**
     * One in-flight artwork request.
     *
     * Lifetime: Qt creates and deletes responses on its pixmap-reader thread (and deletes them
     * early when a request is cancelled, e.g. a delegate scrolled away). So the response is only
     * ever touched on its own thread: the worker posts the result as a queued call *targeted at
     * the response*, which Qt discards if the response is deleted first. The post itself happens
     * under State->Mutex with State->Owner still set; the destructor clears Owner under the same
     * mutex, so `this` can't be destroyed while it is being posted to.
     */
    class ThumbnailResponse final : public QQuickImageResponse {
    public:
        struct State {
            std::mutex Mutex;
            ThumbnailResponse* Owner = nullptr;
        };

        ThumbnailResponse(const QString& Id, const QSize& RequestedSize) : Shared(std::make_shared<State>()) {
            Shared->Owner = this;
            // Id = "<sizePx>/<url-encoded URL>"
            const qsizetype Slash = Id.indexOf('/');
            const int SizePx = Slash > 0 ? Id.left(Slash).toInt() : 0;
            const QString Url = QUrl::fromPercentEncoding(Id.mid(Slash + 1).toUtf8());
            Engine* E = AppContext::GetEngine();
            if (!E || !Url.startsWith(QStringLiteral("https://"))) {
                ErrorText = QStringLiteral("artwork unavailable");
                QMetaObject::invokeMethod(this, [this] { emit finished(); }, Qt::QueuedConnection);
                return;
            }
            E->GetThumbnail(S(Url), SizePx, [Shared = Shared, RequestedSize, Id](Result<std::string> Bytes) {
                // Worker thread: decode here, never on the GUI or reader thread.
                QImage Decoded = Bytes ? DecodeImage(QByteArray(Bytes->data(), static_cast<qsizetype>(Bytes->size())), RequestedSize) : QImage{};
                ArtMemory::Put(Id, Decoded); // the next page that shows it has it on its first frame (ADR-0188)
                QString Error = Bytes ? QString() : Q(Bytes.error().Message);
                std::scoped_lock Lock(Shared->Mutex);
                if (ThumbnailResponse* Owner = Shared->Owner) {
                    QMetaObject::invokeMethod(
                        Owner,
                        [Owner, Decoded = std::move(Decoded), Error = std::move(Error)]() mutable {
                            Owner->Loaded = std::move(Decoded);
                            if (Owner->Loaded.isNull()) {
                                Owner->ErrorText = Error.isEmpty() ? QStringLiteral("artwork could not be decoded") : Error;
                            }
                            emit Owner->finished();
                        },
                        Qt::QueuedConnection);
                }
            });
        }

        ~ThumbnailResponse() override {
            std::scoped_lock Lock(Shared->Mutex);
            Shared->Owner = nullptr;
        }

        QQuickTextureFactory* textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(Loaded); }
        QString errorString() const override { return ErrorText; }

    private:
        std::shared_ptr<State> Shared;
        QImage Loaded;
        QString ErrorText;
    };
} // namespace

QQuickImageResponse* ThumbnailImageProvider::requestImageResponse(const QString& Id, const QSize& RequestedSize) {
    return new ThumbnailResponse(Id, RequestedSize);
}

QString ThumbnailImageProvider::SourceFor(const QString& Url, const int SizePx) {
    if (Url.isEmpty()) {
        return {};
    }
    return QStringLiteral("image://thumb/%1/%2").arg(SizePx).arg(QString::fromUtf8(QUrl::toPercentEncoding(Url)));
}

// --- ArtMemory ---

namespace {
    /** The process-wide ArtMemory store. */
    struct ArtMemoryState {
        /** Guards Images (puts come from engine workers, gets from the GUI thread). */
        std::mutex Mutex;
        /** Cost in KiB, so the 64 MB bound fits QCache's cost type comfortably. */
        QCache<QString, QImage> Images{ArtMemory::MaxBytes / 1024};
    };

    ArtMemoryState& Memory() {
        static ArtMemoryState State;
        return State;
    }
} // namespace

void ArtMemory::Put(const QString& Id, const QImage& Image) {
    if (Image.isNull() || Id.isEmpty()) {
        return;
    }
    const qsizetype Cost = std::max<qsizetype>(1, Image.sizeInBytes() / 1024);
    ArtMemoryState& M = Memory();
    std::scoped_lock Lock(M.Mutex);
    M.Images.insert(Id, new QImage(Image), Cost); // QCache takes ownership; an image over the bound is not kept
}

QImage ArtMemory::Get(const QString& Id) {
    ArtMemoryState& M = Memory();
    std::scoped_lock Lock(M.Mutex);
    const QImage* Found = M.Images.object(Id);
    return Found ? *Found : QImage{};
}

bool ArtMemory::Contains(const QString& Id) {
    ArtMemoryState& M = Memory();
    std::scoped_lock Lock(M.Mutex);
    return M.Images.contains(Id);
}

void ArtMemory::Clear() {
    ArtMemoryState& M = Memory();
    std::scoped_lock Lock(M.Mutex);
    M.Images.clear();
}

qsizetype ArtMemory::Bytes() {
    ArtMemoryState& M = Memory();
    std::scoped_lock Lock(M.Mutex);
    return M.Images.totalCost() * 1024;
}

QImage ArtMemoryProvider::requestImage(const QString& Id, QSize* Size, const QSize&) {
    QImage Image = ArtMemory::Get(Id);
    if (Size) {
        *Size = Image.size();
    }
    return Image;
}

QString ArtMemoryProvider::SourceFor(const QString& Url, const int SizePx) {
    const QString Async = ThumbnailImageProvider::SourceFor(Url, SizePx);
    if (Async.isEmpty()) {
        return {};
    }
    const QString Id = Async.mid(QStringLiteral("image://thumb/").size());
    return ArtMemory::Contains(Id) ? QStringLiteral("image://thumbmem/") + Id : Async;
}

// --- PaletteExtractor ---

PaletteExtractor::PaletteExtractor(QObject* Parent) : QObject(Parent) {
    Palette = ExtractPalette({});
}

void PaletteExtractor::SetSource(const QString& Value) {
    if (Source == Value) {
        return;
    }
    Source = Value;
    emit sourceChanged();
    const int ThisLoad = ++Generation;
    Engine* E = AppContext::GetEngine();
    if (!E || !Source.startsWith(QStringLiteral("https://"))) {
        Apply(ExtractPalette({}));
        return;
    }
    E->GetThumbnail(S(Source), 120, [this, Self = QPointer<QObject>(this), ThisLoad](Result<std::string> Bytes) {
        ArtPalette Computed = ExtractPalette(Bytes ? DecodeImage(QByteArray(Bytes->data(), static_cast<qsizetype>(Bytes->size())), QSize(120, 120)) : QImage{});
        PostToGui(Self, [this, ThisLoad, Computed] {
            if (ThisLoad == Generation) {
                Apply(Computed);
            }
        });
    });
}

void PaletteExtractor::Apply(const ArtPalette& NewPalette) {
    Palette = NewPalette;
    emit paletteChanged();
}

} // namespace unsignedhx
