#pragma once
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Lyrics/LyricsBackend.h"
#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx {
    /**
     * @brief The lyrics of the current track for the lyrics view (plan 8.4) and share mode (8.5).
     *
     * Rows are lyric lines (roles: text, startMs, endMs, verse, verseStart, words, selected).
     * The view drives it with one `tick()` per display frame (a FrameAnimation). A tick
     * interpolates the playhead between clock reads, asks Locate for the cursor once, and emits
     * only what changed: `lineIndex` (cursorChanged) a few times a minute, the fill
     * (`fillWord`, `fillProgress`, `lineProgress`: progressChanged) every frame while a line
     * plays, the gap indicator (gapChanged) only in a gap. Delegates read the fill only when
     * they are the active line, so a frame re-evaluates one delegate's bindings, not the list's.
     *
     * **Clock.** The backend clock is read at most every ClockReadIntervalMs. Between reads the
     * position advances with a monotonic timer while `playing`. A read that moves less than
     * ClockSnapToleranceMs from the prediction is ignored (no jitter); a read that didn't change
     * since the last one is ignored too (a coarse clock repeats itself between updates); anything
     * else re-anchors (a seek, a stall, drift).
     *
     * **Offset.** Lines are shown at `StartMs + OffsetMs` (positive = lyrics later). The model
     * keeps the document with OffsetMs = 0 and its own offset, and asks Locate for
     * `position - offset`, so the result is right whether or not Locate applies Doc.OffsetMs.
     *
     * **Fill.** One shape for both kinds of timing: `fillWord` / `fillProgress` say how far the
     * wipe is in the active line's `words`. Word-timed lines use Locate's word cursor; line-timed
     * lines spread `lineProgress` over their words by character count (a smooth per-line fill).
     *
     * **Loading** is lazy, like RelatedModel: nothing is fetched until `active`, and a video id is
     * fetched once while it stays current; after an error only reload() tries again.
     *
     * @note GUI thread only. Fetch completions are marshalled with PostToGui; stale replies (an
     *       older video id) are dropped by a generation number.
     * @see LyricsBackend, docs/engine/LYRICS.md ("Lyrics view")
     */
    class LyricsModel : public QAbstractListModel {
        Q_OBJECT
        QML_ELEMENT
        /** The track to show (bind to PlayerBridge.videoId). */
        Q_PROPERTY(QString videoId READ GetVideoId WRITE SetVideoId NOTIFY videoIdChanged)
        /** Fetch only while true (the lyrics are on screen). */
        Q_PROPERTY(bool active READ IsActive WRITE SetActive NOTIFY activeChanged)
        /** The playhead advances between clock reads only while true (bind to PlayerBridge.playing). */
        Q_PROPERTY(bool playing READ IsPlaying WRITE SetPlaying NOTIFY playingChanged)
        /** "idle" (no track), "loading", "ready", "none" (the track has no lyrics), "error". */
        Q_PROPERTY(QString status READ GetStatus NOTIFY statusChanged)
        /** The last error, empty if none. */
        Q_PROPERTY(QString error READ GetError NOTIFY statusChanged)
        /** Lines carry times (false: a plain, unhighlighted list). */
        Q_PROPERTY(bool synced READ IsSynced NOTIFY statusChanged)
        /** At least one line has word timing (karaoke wipe). */
        Q_PROPERTY(bool wordTimed READ IsWordTimed NOTIFY statusChanged)
        /** The source line shown under the lyrics. */
        Q_PROPERTY(QString attribution READ GetAttribution NOTIFY statusChanged)
        /** The user's nudge for this track, ms (positive = lyrics later). */
        Q_PROPERTY(qint64 offsetMs READ GetOffsetMs NOTIFY offsetChanged)
        /** Active line, or -1 (before the first line, or unsynced). */
        Q_PROPERTY(int lineIndex READ GetLineIndex NOTIFY cursorChanged)
        /** 0..1 through the active line. */
        Q_PROPERTY(qreal lineProgress READ GetLineProgress NOTIFY progressChanged)
        /** Word of the active line the wipe is in (-1: none yet). Own signal: only the word it names reads fillProgress. */
        Q_PROPERTY(int fillWord READ GetFillWord NOTIFY fillWordChanged)
        /** 0..1 through fillWord. */
        Q_PROPERTY(qreal fillProgress READ GetFillProgress NOTIFY progressChanged)
        /** In an instrumental gap (the three dots show). */
        Q_PROPERTY(bool inGap READ IsInGap NOTIFY gapChanged)
        /** 0..1 through the gap. */
        Q_PROPERTY(qreal gapProgress READ GetGapProgress NOTIFY gapChanged)
        /** Interpolated playhead in track time, ms (as of the last tick). */
        Q_PROPERTY(qint64 positionMs READ GetPositionMs NOTIFY progressChanged)
        /** Fixed playhead for previews and tests (ms); -1 (default) uses the backend clock. */
        Q_PROPERTY(qint64 previewPositionMs READ GetPreviewPositionMs WRITE SetPreviewPositionMs NOTIFY previewPositionChanged)
        /** Number of selected lines (share mode). */
        Q_PROPERTY(int selectedCount READ GetSelectedCount NOTIFY selectionChanged)
        /** Selected lines in order; "" marks a verse break or a skipped stretch (share cards space them). */
        Q_PROPERTY(QStringList selectedLines READ GetSelectedLines NOTIFY selectionChanged)

    public:
        /** Row roles. */
        enum Role {
            TextRole = Qt::UserRole + 1,
            StartRole,
            EndRole,
            VerseRole,
            VerseStartRole,
            WordsRole,
            SelectedRole,
            /** The row could be picked next without leaving a gap (contiguous selection, ADR-0180). */
            SelectableRole,
        };
        Q_ENUM(Role)

        /** The backend clock is read at most this often (the view interpolates in between). */
        static constexpr qint64 ClockReadIntervalMs = 100;
        /** A clock read this close to the prediction is ignored (no visible jitter). */
        static constexpr qint64 ClockSnapToleranceMs = 30;
        /** The nudge stays within ± this (a 10 s misalignment is the wrong lyrics, not an offset). */
        static constexpr qint64 MaxOffsetMs = 10000;

        /** @brief Uses the Engine from AppContext (MakeEngineLyricsBackend). */
        explicit LyricsModel(QObject* Parent = nullptr);
        /**
         * @brief Test constructor.
         * @param InBackend Fetch, offset, clock and Locate to use.
         */
        explicit LyricsModel(LyricsBackend InBackend, QObject* Parent = nullptr);
        ~LyricsModel() override;

        // --- QAbstractListModel ---
        int rowCount(const QModelIndex& Parent = {}) const override;
        QVariant data(const QModelIndex& Index, int Role) const override;
        QHash<int, QByteArray> roleNames() const override;

        // --- Properties ---
        QString GetVideoId() const { return VideoId; }
        void SetVideoId(const QString& Value);
        bool IsActive() const { return bActive; }
        void SetActive(bool bValue);
        bool IsPlaying() const { return bPlaying; }
        void SetPlaying(bool bValue);
        QString GetStatus() const { return Status; }
        QString GetError() const { return Error; }
        bool IsSynced() const { return Doc.bSynced; }
        bool IsWordTimed() const { return Doc.bWordTimed; }
        QString GetAttribution() const { return Attribution; }
        qint64 GetOffsetMs() const { return OffsetMs; }
        int GetLineIndex() const { return Cursor.LineIndex; }
        qreal GetLineProgress() const { return Cursor.LineProgress; }
        int GetFillWord() const { return FillWord; }
        qreal GetFillProgress() const { return FillProgress; }
        bool IsInGap() const { return Cursor.bInGap; }
        qreal GetGapProgress() const { return Cursor.GapProgress; }
        qint64 GetPositionMs() const { return PositionMs; }
        qint64 GetPreviewPositionMs() const { return PreviewPositionMs; }
        void SetPreviewPositionMs(qint64 Value);
        int GetSelectedCount() const { return SelectedCount; }
        QStringList GetSelectedLines() const;

        // --- Playback sync ---
        /** @brief One display frame: interpolate the playhead, locate once, emit what changed. */
        Q_INVOKABLE void tick();
        /**
         * @brief Re-anchors the playhead now (after a seek).
         * @param PositionMs The known new position, or -1 to read the clock.
         */
        Q_INVOKABLE void resync(qint64 PositionMs = -1);
        /** @brief Where clicking a line seeks: its StartMs + the offset (-1 for an unsynced line or a bad row). */
        Q_INVOKABLE qint64 seekTarget(int Row) const;
        /** @brief Moves the lyrics by DeltaMs (the ±50 ms buttons) and persists it through the backend. */
        Q_INVOKABLE void nudgeOffset(int DeltaMs);
        /** @brief Fetches again (retry after an error). */
        Q_INVOKABLE void reload();
        /**
         * @brief Shows a document given as a map instead of fetching (tests, skin previews).
         * @param Value {synced, attribution, offsetMs, lines: [{text, startMs, endMs, verse, words: [{text, startMs, endMs}]}]}.
         *        Text is kept as plain text; sizes are capped (2000 lines, 400 words per line, 2000 chars per line).
         */
        Q_INVOKABLE void showDocument(const QVariantMap& Value);

        // --- Share selection (8.5.1) ---
        // The selection is always one contiguous block of lines (ADR-0180): with nothing selected
        // any line or verse starts it; after that it only grows at its ends, shrinks at its ends,
        // and Shift+click fills up to a line. Nothing can leave a gap.
        /**
         * @brief Selects with a click (or Enter on a focused line).
         * @param Row The clicked line.
         * @param bExtend Shift held: the block grows to Row, filling the lines in between.
         *        Without Shift: an empty selection starts at Row; the line just above or below the
         *        block extends it; the block's first or last line is deselected; any other line
         *        (inside the block, or not touching it) changes nothing.
         */
        Q_INVOKABLE void clickSelect(int Row, bool bExtend);
        /** @brief Starts a drag at Row; ignored unless Row is free to pick (isSelectable). */
        Q_INVOKABLE void beginDragSelect(int Row);
        /** @brief Drag moved over Row: the block at beginDragSelect grown to cover the dragged range. */
        Q_INVOKABLE void dragSelectTo(int Row);
        /** @brief Adds Row's verse (Line.Verse) when nothing is selected or the verse touches the block. */
        Q_INVOKABLE void selectVerse(int Row);
        /** @brief Selects every line. */
        Q_INVOKABLE void selectAll();
        /** @brief Clears the selection. */
        Q_INVOKABLE void clearSelection();
        /** @brief True if Row is selected. */
        Q_INVOKABLE bool isSelected(int Row) const;
        /** @brief True if Row can be picked next: nothing is selected, or Row touches the block. */
        Q_INVOKABLE bool isSelectable(int Row) const;

        // --- C++ ---
        /** @brief Replaces the backend (tests). Resets nothing: call before setting videoId. */
        void SetBackend(LyricsBackend InBackend) { Backend = std::move(InBackend); }
        /** @brief Shows a document as if the backend had returned it (tests). */
        void ApplyDocument(Lyrics::Document InDoc);
        /** @brief Restarts the interpolation timer at a given elapsed value (tests drive time with it). */
        void SetElapsedSourceForTesting(std::function<qint64()> Source) { ElapsedSource = std::move(Source); }

    signals:
        void videoIdChanged();
        void activeChanged();
        void playingChanged();
        void statusChanged();
        void offsetChanged();
        void cursorChanged();
        void progressChanged();
        void fillWordChanged();
        void gapChanged();
        void previewPositionChanged();
        void selectionChanged();

    private:
        /** Per-line data the view and the fill need, built once per document. */
        struct LineInfo {
            /** The line's words as QML maps ({text}), built once. */
            QVariantList Words;
            /** Cumulative end of each word as a fraction of the line's characters (line-timed fill). */
            std::vector<float> WordEnds;
            /** First line of a verse (the view adds space above it). */
            bool bVerseStart = false;
        };

        /** Fetches if active, a video id is set, and it isn't loaded, loading or failed yet. */
        void MaybeLoad();
        /** Sets status and error and notifies. */
        void SetStatus(const QString& NewStatus, const QString& NewError = {});
        /** Clears the document, cursor and selection (one model reset). */
        void ClearDocument();
        /** Milliseconds from the monotonic timer (or the test source). */
        qint64 Elapsed() const;
        /** Reads the backend clock (0 without one). */
        qint64 ReadClock() const;
        /** Locates PositionMs and emits what changed. */
        void UpdateCursor();
        /** The selected block as {first, last} rows, or {-1, -1} when nothing is selected. */
        std::pair<int, int> SelectedBlock() const;
        /** Replaces the selection with the rows [First, Last] (in order), or clears it when First < 0. */
        void SelectBlock(int First, int Last);
        /** Replaces the whole selection with Flags (emits per changed row). */
        void SetSelection(const std::vector<char>& Flags);

        /** Fetch, offset, clock, Locate. */
        LyricsBackend Backend;
        /** The document, OffsetMs zeroed (the model applies OffsetMs itself). */
        Lyrics::Document Doc;
        /** Per-line view data, parallel to Doc.Lines. */
        std::vector<LineInfo> Info;
        /** Selection flags, parallel to Doc.Lines. */
        std::vector<char> Selected;
        /** The block when the current drag started ({-1, -1}: none). */
        std::pair<int, int> DragBase{-1, -1};
        /** Monotonic time for interpolation. */
        QElapsedTimer Timer;
        /** Test override for Elapsed(). */
        std::function<qint64()> ElapsedSource;

        /** Current track. */
        QString VideoId;
        /** Document's video id (empty when nothing is loaded). */
        QString LoadedFor;
        /** Video id of the fetch in flight. */
        QString LoadingFor;
        /** Status (see the property). */
        QString Status = QStringLiteral("idle");
        /** Last error. */
        QString Error;
        /** Source attribution. */
        QString Attribution;
        /** Bumped per fetch and per document change; a reply for an older one is dropped. */
        quint64 Generation = 0;
        /** The view is showing the lyrics. */
        bool bActive = false;
        /** The track is playing. */
        bool bPlaying = false;
        /** The nudge, ms. */
        qint64 OffsetMs = 0;
        /** Last cursor from Locate. */
        Lyrics::Cursor Cursor;
        /** Unified fill: word and fraction. */
        int FillWord = -1;
        /** Unified fill fraction. */
        qreal FillProgress = 0.0;
        /** Interpolated playhead at the last tick. */
        qint64 PositionMs = 0;
        /** Fixed playhead, or -1. */
        qint64 PreviewPositionMs = -1;
        /** Clock value at the anchor. */
        qint64 AnchorPositionMs = 0;
        /** Elapsed() at the anchor. */
        qint64 AnchorElapsedMs = 0;
        /** Elapsed() at the last clock read. */
        qint64 LastReadElapsedMs = 0;
        /** The last raw clock value (a repeat means a coarse clock that hasn't moved yet). */
        qint64 LastClockValueMs = -1;
        /** An anchor exists. */
        bool bAnchored = false;
        /** Row the last plain click selected (shift-click extends from it), or -1. */
        int SelectAnchor = -1;
        /** Row where the current drag started, or -1. */
        int DragStart = -1;
        /** Number of selected rows. */
        int SelectedCount = 0;
    };
} // namespace unsignedhx
