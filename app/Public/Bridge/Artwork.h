#pragma once
#include <QColor>
#include <QImage>
#include <QObject>
#include <QQuickAsyncImageProvider>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace unsignedhx {
    /** @brief Colours derived from artwork (plan 6.3). */
    struct ArtPalette {
        /** Most common colour (average of the largest colour cluster). */
        QColor Dominant;
        /** Most saturated, mid-bright colour with real coverage (accents, highlights). */
        QColor Vibrant;
        /** Low-saturation colour (secondary text on art backgrounds). */
        QColor Muted;
        /** Dominant pushed dark enough for white text on top (Now Playing, lyrics, share cards). */
        QColor Dark;
        /** False if the image was empty. */
        bool bValid = false;
    };

    /**
     * @brief Palette from an image: downscale to 48 px, bucket colours (4 bits/channel), then
     *        pick dominant/vibrant/muted from the populations. Pure, so it's unit-tested.
     *
     * Dark is the dominant colour darkened until white text reaches about 7:1 contrast
     * (WCAG AAA), so backgrounds built on it stay readable whatever the artwork.
     */
    ArtPalette ExtractPalette(const QImage& Image);

    /** @brief WCAG relative luminance of a colour (0..1). */
    double RelativeLuminance(const QColor& Colour);

    /**
     * @brief The artwork format from magic bytes: "png", "jpeg", "webp", or empty for anything
     *        else (gif, tga, tiff, ico, svg, bmp, ...).
     * @param Bytes The start of the (untrusted) data.
     */
    QByteArray SniffArtworkFormat(const QByteArray& Bytes);

    /**
     * @brief Decodes untrusted image bytes safely: only jpeg, png and webp (sniffed by
     *        SniffArtworkFormat, decoded by that one plugin, no format auto-detection), at most
     *        4096×4096 and 64 MB decoded, then scales to RequestedSize if given. Returns a null
     *        image on any failure.
     */
    QImage DecodeImage(const QByteArray& Bytes, const QSize& RequestedSize);

    /**
     * @brief `image://thumb/<sizePx>/<url-encoded https URL>`: artwork through the engine's
     *        ThumbnailCache (host allowlist, disk + memory cache), decoded off the GUI thread.
     */
    class ThumbnailImageProvider final : public QQuickAsyncImageProvider {
    public:
        QQuickImageResponse* requestImageResponse(const QString& Id, const QSize& RequestedSize) override;

        /** @brief Builds the image source URL for QML (`ArtUrl` in QML does the same). */
        static QString SourceFor(const QString& Url, int SizePx);
    };

    /**
     * @brief Palette of an artwork URL for QML (Now Playing background, lyrics, share cards).
     *
     * Set `source` (an https artwork URL), and `dominant`, `vibrant`, `muted` and `dark` update
     * when the image has loaded. Until then, and on failure, they keep the fallback colours.
     */
    class PaletteExtractor : public QObject {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString source READ GetSource WRITE SetSource NOTIFY sourceChanged)
        Q_PROPERTY(QColor dominant READ GetDominant NOTIFY paletteChanged)
        Q_PROPERTY(QColor vibrant READ GetVibrant NOTIFY paletteChanged)
        Q_PROPERTY(QColor muted READ GetMuted NOTIFY paletteChanged)
        Q_PROPERTY(QColor dark READ GetDark NOTIFY paletteChanged)
        Q_PROPERTY(bool ready READ IsReady NOTIFY paletteChanged)

    public:
        explicit PaletteExtractor(QObject* Parent = nullptr);

        QString GetSource() const { return Source; }
        void SetSource(const QString& Value);
        QColor GetDominant() const { return Palette.Dominant; }
        QColor GetVibrant() const { return Palette.Vibrant; }
        QColor GetMuted() const { return Palette.Muted; }
        QColor GetDark() const { return Palette.Dark; }
        bool IsReady() const { return Palette.bValid; }

        /** @brief Applies a palette (GUI thread). Public for tests. */
        void Apply(const ArtPalette& NewPalette);

    signals:
        void sourceChanged();
        void paletteChanged();

    private:
        QString Source;
        ArtPalette Palette;
        int Generation = 0;
    };
} // namespace unsignedhx
