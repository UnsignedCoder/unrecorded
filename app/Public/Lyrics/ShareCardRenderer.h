#pragma once
#include <functional>

#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <QQuickItem>

namespace unsignedhx {
    /**
     * @brief Turns a share card into images and hands them out (plan 8.6): Save PNG, Copy image, Share.
     *
     * The card is any QQuickItem (normally ShareCard.qml, or a skin's override). It is grabbed
     * offscreen with QQuickItem::grabToImage at `scale` times its logical size (3×: a 360 × 640
     * card becomes 1080 × 1920), so the preview can be shown scaled down while the export is
     * full size. A card with pages exposes an int `page` property; the renderer steps it through
     * 0..pageCount-1 for Save and puts it back afterwards.
     *
     * PNG encoding and file writes run on a QThreadPool worker; only the grab, the clipboard and
     * the share sheet touch the GUI thread (they must). Results arrive as `finished(action, ok,
     * message)`; one action runs at a time (`busy`).
     *
     * **What leaves the app:** Save writes only to the path the user picked in the file dialog
     * (pages get "-page-N" next to it, never overwriting an existing file). Copy puts the image
     * plus "Title · Artist" text on the clipboard. Share offers the image (bitmap + in-memory
     * file) with the title and artist. Nothing else: no ids, URLs or lyrics text as text.
     *
     * fitLyrics() is the auto-fit typography (8.5.4): the largest font size whose wrapped lines
     * fit the card's text box, and, when even the minimum doesn't fit, the tall-layout height and
     * the page split for the user to pick from.
     *
     * @see ShareCard.qml, ShareSheet.h, docs/engine/LYRICS.md ("Share cards")
     */
    class ShareCardRenderer : public QObject {
        Q_OBJECT
        QML_ELEMENT
        /** An action is running. */
        Q_PROPERTY(bool busy READ IsBusy NOTIFY busyChanged)
        /** Export scale (device pixels per card unit), 1..4. Default 3. */
        Q_PROPERTY(qreal scale READ GetScale WRITE SetScale NOTIFY scaleChanged)

    public:
        /** Line height of card text as a multiple of the font's line spacing (ShareCard.qml uses the same). */
        static constexpr qreal LineHeight = 1.18;
        /** Fraction of the text box the fit may use (QML and our measure can differ by a rounding or two). */
        static constexpr qreal FitMargin = 0.97;

        explicit ShareCardRenderer(QObject* Parent = nullptr);
        ~ShareCardRenderer() override;

        bool IsBusy() const { return bBusy; }
        qreal GetScale() const { return Scale; }
        void SetScale(qreal Value);

        /**
         * @brief Auto-fit (8.5.4).
         * @param Lines Card lines ("" = a blank line between verses).
         * @param Width Text box width (card units).
         * @param Height Text box height (card units).
         * @param Family Font family.
         * @param Weight QFont weight (100..900).
         * @param MaxPx Largest font size to try.
         * @param MinPx Smallest acceptable size (the readability floor).
         * @return {pixelSize, fits, tallHeight (text height at MinPx), pages: [[line, ...], ...] packed at MinPx,
         *          lineHeight}. When fits is false, pixelSize is MinPx and the caller offers tall or pages.
         */
        Q_INVOKABLE QVariantMap fitLyrics(const QStringList& Lines, qreal Width, qreal Height, const QString& Family, int Weight, qreal MaxPx,
                                          qreal MinPx) const;

        /**
         * @brief Saves the card as PNG to the file the user picked (all pages when PageCount > 1).
         * @param Card The card item.
         * @param File The file dialog's result (a local file URL; ".png" is added if missing).
         * @param PageCount Pages to write (1 = just the card as shown).
         */
        Q_INVOKABLE void save(QQuickItem* Card, const QUrl& File, int PageCount);
        /** @brief Where the save dialog starts: the Pictures folder and ShareFileName(Title). */
        Q_INVOKABLE QUrl suggestedSaveUrl(const QString& Title) const;
        /** @brief Copies the card (its current page) and "Title · Artist" to the clipboard. */
        Q_INVOKABLE void copy(QQuickItem* Card, const QString& Title, const QString& Artist);
        /** @brief Opens the Windows share sheet with the card (its current page), title and artist. */
        Q_INVOKABLE void share(QQuickItem* Card, const QString& Title, const QString& Artist);

        // --- C++ (tests, other callers) ---
        /** @brief Grabs Card at `scale`; Done gets a null image if the item can't be grabbed. GUI thread. */
        void Render(QQuickItem* Card, std::function<void(QImage)> Done);
        /** @brief Grabs pages 0..Count-1 (setting the card's `page`), then restores it. */
        void RenderPages(QQuickItem* Card, int Count, std::function<void(QList<QImage>)> Done);
        /**
         * @brief The local path a save may write, from the dialog URL: a local, absolute file path
         *        ending in .png, with no alternate data stream. Empty if the URL is not acceptable.
         */
        static QString SavePathFor(const QUrl& File);
        /** @brief "dir/name-page-3.png" for page Index (0-based) of Base ("dir/name.png"). */
        static QString PagePath(const QString& Base, int Index);
        /** @brief Path, or "name (2).png", "name (3).png"... if Path exists (multi-page saves never overwrite). */
        static QString UniquePath(const QString& Path);
        /** @brief A file name for the share sheet ("Title lyrics.png"), stripped of characters Windows forbids. */
        static QString ShareFileName(const QString& Title);

    signals:
        void busyChanged();
        void scaleChanged();
        /**
         * @brief An action ended.
         * @param action "save", "copy" or "share".
         * @param ok It worked.
         * @param message What to toast ("Saved 3 images", "Couldn't save: ...").
         */
        void finished(const QString& action, bool ok, const QString& message);

    private:
        /** Marks busy (returns false if an action is already running). */
        bool Begin();
        /** Clears busy and emits finished. */
        void End(const QString& Action, bool bOk, const QString& Message);
        /** Grabs page Index of Count into Out, then the next, then calls Done. */
        void RenderNext(QPointer<QQuickItem> Card, int Index, int Count, QVariant OriginalPage, QList<QImage> Out,
                        std::function<void(QList<QImage>)> Done);

        /** Export scale. */
        qreal Scale = 3.0;
        /** An action is running. */
        bool bBusy = false;
    };
} // namespace unsignedhx
