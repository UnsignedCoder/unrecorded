#include "app/Public/Lyrics/LyricsModel.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx {

namespace {
    /** showDocument() caps: a map from QML is untrusted input too. */
    constexpr int MaxLines = 2000;
    constexpr int MaxWordsPerLine = 400;
    constexpr int MaxCharsPerLine = 2000;

    /** A coarse clock that hasn't moved for this long while "playing" means a stall: follow it. */
    constexpr qint64 StallMs = 1500;

    /** Splits a line into words, each keeping its trailing spaces (they wrap with the word). */
    QStringList SplitWords(const QString& Text) {
        QStringList Out;
        qsizetype Start = 0;
        const qsizetype N = Text.size();
        while (Start < N) {
            qsizetype End = Start;
            while (End < N && !Text.at(End).isSpace()) {
                ++End;
            }
            while (End < N && Text.at(End).isSpace()) {
                ++End;
            }
            Out << Text.mid(Start, End - Start);
            Start = End;
        }
        return Out;
    }

    /** True when two floats differ visibly (a 1/2000 fill step is under a pixel on any line). */
    bool Moved(const qreal A, const qreal B) {
        return std::abs(A - B) > 0.0005;
    }
} // namespace

LyricsModel::LyricsModel(QObject* Parent) : LyricsModel(MakeEngineLyricsBackend(AppContext::GetEngine()), Parent) {}

LyricsModel::LyricsModel(LyricsBackend InBackend, QObject* Parent) : QAbstractListModel(Parent), Backend(std::move(InBackend)) {
    Timer.start();
}

LyricsModel::~LyricsModel() = default;

int LyricsModel::rowCount(const QModelIndex& Parent) const {
    return Parent.isValid() ? 0 : static_cast<int>(Doc.Lines.size());
}

QVariant LyricsModel::data(const QModelIndex& Index, const int Role) const {
    if (!Index.isValid() || Index.row() < 0 || Index.row() >= rowCount()) {
        return {};
    }
    const std::size_t Row = static_cast<std::size_t>(Index.row());
    const Lyrics::Line& Line = Doc.Lines[Row];
    switch (static_cast<LyricsModel::Role>(Role)) {
        case TextRole: return Q(Line.Text);
        case StartRole: return QVariant::fromValue<qint64>(Line.StartMs);
        case EndRole: return QVariant::fromValue<qint64>(Line.EndMs);
        case VerseRole: return Line.Verse;
        case VerseStartRole: return Info[Row].bVerseStart;
        case WordsRole: return Info[Row].Words;
        case SelectedRole: return Selected[Row] != 0;
        case SelectableRole: return isSelectable(Index.row());
    }
    return {};
}

QHash<int, QByteArray> LyricsModel::roleNames() const {
    return {{TextRole, "text"},         {StartRole, "startMs"}, {EndRole, "endMs"},          {VerseRole, "verse"},
            {VerseStartRole, "verseStart"}, {WordsRole, "words"},   {SelectedRole, "selected"}, {SelectableRole, "selectable"}};
}

void LyricsModel::SetVideoId(const QString& Value) {
    if (Value == VideoId) {
        return;
    }
    VideoId = Value;
    if (LoadedFor != VideoId) {
        ClearDocument();
        LoadedFor.clear();
    }
    bAnchored = false; // a new track starts from its own clock
    SetStatus(LoadedFor == VideoId && !LoadedFor.isEmpty() ? QStringLiteral("ready") : QStringLiteral("idle"));
    emit videoIdChanged();
    MaybeLoad();
}

void LyricsModel::SetActive(const bool bValue) {
    if (bValue == bActive) {
        return;
    }
    bActive = bValue;
    emit activeChanged();
    MaybeLoad();
}

void LyricsModel::SetPlaying(const bool bValue) {
    if (bValue == bPlaying) {
        return;
    }
    // Freeze (or restart) the prediction where it is now, so pausing doesn't jump.
    if (bAnchored) {
        const qint64 Now = Elapsed();
        AnchorPositionMs = AnchorPositionMs + (bPlaying ? Now - AnchorElapsedMs : 0);
        AnchorElapsedMs = Now;
    }
    bPlaying = bValue;
    emit playingChanged();
}

void LyricsModel::SetPreviewPositionMs(const qint64 Value) {
    const qint64 Clamped = std::max<qint64>(-1, Value);
    if (Clamped == PreviewPositionMs) {
        return;
    }
    PreviewPositionMs = Clamped;
    emit previewPositionChanged();
    tick();
}

QStringList LyricsModel::GetSelectedLines() const {
    QStringList Out;
    int Previous = -1;
    for (std::size_t Row = 0; Row < Selected.size(); ++Row) {
        if (!Selected[Row]) {
            continue;
        }
        const int R = static_cast<int>(Row);
        if (Previous >= 0 && (R != Previous + 1 || Doc.Lines[Row].Verse != Doc.Lines[static_cast<std::size_t>(Previous)].Verse)) {
            Out << QString(); // a verse break or a skipped stretch: the card leaves a gap
        }
        Out << Q(Doc.Lines[Row].Text);
        Previous = R;
    }
    return Out;
}

// --- Playback sync ---

void LyricsModel::tick() {
    if (PreviewPositionMs >= 0) {
        PositionMs = PreviewPositionMs;
        UpdateCursor();
        return;
    }
    const qint64 Now = Elapsed();
    qint64 Predicted = bAnchored ? AnchorPositionMs + (bPlaying ? Now - AnchorElapsedMs : 0) : 0;
    if (!bAnchored || Now - LastReadElapsedMs >= ClockReadIntervalMs) {
        LastReadElapsedMs = Now;
        const qint64 Clock = ReadClock();
        const bool bRepeat = Clock == LastClockValueMs;
        LastClockValueMs = Clock;
        const bool bStalled = bRepeat && Predicted - Clock > StallMs;
        if (!bAnchored || !bPlaying || bStalled || (!bRepeat && std::llabs(Clock - Predicted) > ClockSnapToleranceMs)) {
            AnchorPositionMs = Clock;
            AnchorElapsedMs = Now;
            bAnchored = true;
            Predicted = Clock;
        }
    }
    PositionMs = std::max<qint64>(0, Predicted);
    UpdateCursor();
}

void LyricsModel::resync(const qint64 Position) {
    const qint64 Now = Elapsed();
    AnchorPositionMs = Position >= 0 ? Position : ReadClock();
    AnchorElapsedMs = Now;
    LastReadElapsedMs = Now;
    // After a seek the old clock value may repeat for a moment; don't let it pull us back.
    LastClockValueMs = Position >= 0 ? ReadClock() : AnchorPositionMs;
    bAnchored = true;
    tick();
}

qint64 LyricsModel::seekTarget(const int Row) const {
    if (!Doc.bSynced || Row < 0 || Row >= rowCount()) {
        return -1;
    }
    return std::max<qint64>(0, Doc.Lines[static_cast<std::size_t>(Row)].StartMs + OffsetMs);
}

void LyricsModel::nudgeOffset(const int DeltaMs) {
    const qint64 Next = std::clamp<qint64>(OffsetMs + DeltaMs, -MaxOffsetMs, MaxOffsetMs);
    if (Next == OffsetMs || LoadedFor.isEmpty()) {
        return;
    }
    OffsetMs = Next;
    emit offsetChanged();
    if (Backend.SetOffset) {
        Backend.SetOffset(S(LoadedFor), OffsetMs);
    }
    UpdateCursor();
}

void LyricsModel::reload() {
    LoadedFor.clear();
    Error.clear();
    SetStatus(QStringLiteral("idle"));
    MaybeLoad();
}

void LyricsModel::showDocument(const QVariantMap& Value) {
    Lyrics::Document NewDoc;
    NewDoc.VideoId = S(VideoId);
    NewDoc.bSynced = Value.value(QStringLiteral("synced")).toBool();
    NewDoc.Attribution = S(Value.value(QStringLiteral("attribution")).toString().left(200));
    NewDoc.OffsetMs = std::clamp<qint64>(Value.value(QStringLiteral("offsetMs")).toLongLong(), -MaxOffsetMs, MaxOffsetMs);
    const QVariantList Lines = Value.value(QStringLiteral("lines")).toList();
    for (const QVariant& Item : Lines.mid(0, MaxLines)) {
        const QVariantMap M = Item.toMap();
        Lyrics::Line Line;
        Line.Text = S(M.value(QStringLiteral("text")).toString().left(MaxCharsPerLine));
        Line.StartMs = M.value(QStringLiteral("startMs")).toLongLong();
        Line.EndMs = M.value(QStringLiteral("endMs")).toLongLong();
        Line.Verse = M.value(QStringLiteral("verse")).toInt();
        for (const QVariant& W : M.value(QStringLiteral("words")).toList().mid(0, MaxWordsPerLine)) {
            const QVariantMap WM = W.toMap();
            Line.Words.push_back({WM.value(QStringLiteral("startMs")).toLongLong(), WM.value(QStringLiteral("endMs")).toLongLong(),
                                  S(WM.value(QStringLiteral("text")).toString().left(MaxCharsPerLine))});
        }
        NewDoc.bWordTimed = NewDoc.bWordTimed || !Line.Words.empty();
        NewDoc.Lines.push_back(std::move(Line));
    }
    ApplyDocument(std::move(NewDoc));
}

void LyricsModel::ApplyDocument(Lyrics::Document InDoc) {
    ++Generation; // a fetch in flight for the old document must not replace this one
    LoadingFor.clear();
    beginResetModel();
    Doc = std::move(InDoc);
    OffsetMs = std::clamp<qint64>(Doc.OffsetMs, -MaxOffsetMs, MaxOffsetMs);
    Doc.OffsetMs = 0; // applied by the model (see the class doc)
    if (!Doc.bSynced) {
        Doc.bWordTimed = false;
    }
    Info.assign(Doc.Lines.size(), {});
    Selected.assign(Doc.Lines.size(), 0);
    for (std::size_t Row = 0; Row < Doc.Lines.size(); ++Row) {
        const Lyrics::Line& Line = Doc.Lines[Row];
        LineInfo& LI = Info[Row];
        LI.bVerseStart = Row > 0 && Line.Verse != Doc.Lines[Row - 1].Verse;
        QStringList Texts;
        if (!Line.Words.empty()) {
            for (const Lyrics::Word& W : Line.Words) {
                Texts << Q(W.Text);
            }
        } else {
            Texts = SplitWords(Q(Line.Text));
        }
        qsizetype Total = 0;
        for (const QString& T : Texts) {
            Total += T.trimmed().size();
        }
        qsizetype Running = 0;
        for (const QString& T : Texts) {
            Running += T.trimmed().size();
            LI.WordEnds.push_back(Total > 0 ? static_cast<float>(Running) / static_cast<float>(Total) : 1.0f);
            LI.Words.push_back(QVariantMap{{QStringLiteral("text"), T}});
        }
    }
    endResetModel();
    SelectAnchor = -1;
    DragStart = -1;
    SelectedCount = 0;
    Attribution = Q(Doc.Attribution);
    LoadedFor = Q(Doc.VideoId).isEmpty() ? (VideoId.isEmpty() ? QStringLiteral("preview") : VideoId) : Q(Doc.VideoId);
    emit offsetChanged();
    emit selectionChanged();
    SetStatus(Doc.Lines.empty() ? QStringLiteral("none") : QStringLiteral("ready"));
    UpdateCursor();
}

// --- Selection ---

void LyricsModel::clickSelect(const int Row, const bool bExtend) {
    if (Row < 0 || Row >= rowCount()) {
        return;
    }
    const auto [First, Last] = SelectedBlock();
    if (First < 0) {
        SelectBlock(Row, Row);
    } else if (bExtend || Row == First - 1 || Row == Last + 1) {
        SelectBlock(std::min(First, Row), std::max(Last, Row)); // Shift fills the gap
    } else if (Row == First) {
        SelectBlock(First == Last ? -1 : First + 1, Last);
    } else if (Row == Last) {
        SelectBlock(First, Last - 1);
    } else {
        return; // inside the block, or not touching it: never a gap, never a split
    }
    SelectAnchor = Row;
}

void LyricsModel::beginDragSelect(const int Row) {
    if (!isSelectable(Row)) {
        DragStart = -1;
        return;
    }
    DragBase = SelectedBlock();
    DragStart = Row;
}

void LyricsModel::dragSelectTo(const int Row) {
    if (DragStart < 0 || Row < 0 || Row >= rowCount()) {
        return;
    }
    int First = std::min(DragStart, Row);
    int Last = std::max(DragStart, Row);
    if (DragBase.first >= 0) {
        First = std::min(First, DragBase.first);
        Last = std::max(Last, DragBase.second);
    }
    SelectBlock(First, Last);
    SelectAnchor = Row;
}

void LyricsModel::selectVerse(const int Row) {
    if (Row < 0 || Row >= rowCount()) {
        return;
    }
    // The verse's run of consecutive lines around Row.
    const int Verse = Doc.Lines[static_cast<std::size_t>(Row)].Verse;
    int VerseFirst = Row;
    int VerseLast = Row;
    while (VerseFirst > 0 && Doc.Lines[static_cast<std::size_t>(VerseFirst - 1)].Verse == Verse) {
        --VerseFirst;
    }
    while (VerseLast + 1 < rowCount() && Doc.Lines[static_cast<std::size_t>(VerseLast + 1)].Verse == Verse) {
        ++VerseLast;
    }
    const auto [First, Last] = SelectedBlock();
    if (First < 0) {
        SelectBlock(VerseFirst, VerseLast);
    } else if (VerseFirst <= Last + 1 && VerseLast >= First - 1) {
        SelectBlock(std::min(First, VerseFirst), std::max(Last, VerseLast));
    } else {
        return; // a verse that doesn't touch the block would leave a gap
    }
    SelectAnchor = Row;
}

void LyricsModel::selectAll() {
    SelectBlock(0, rowCount() - 1);
}

void LyricsModel::clearSelection() {
    SelectBlock(-1, -1);
    SelectAnchor = -1;
}

bool LyricsModel::isSelected(const int Row) const {
    return Row >= 0 && Row < rowCount() && Selected[static_cast<std::size_t>(Row)] != 0;
}

bool LyricsModel::isSelectable(const int Row) const {
    if (Row < 0 || Row >= rowCount()) {
        return false;
    }
    const auto [First, Last] = SelectedBlock();
    return First < 0 || (Row >= First - 1 && Row <= Last + 1);
}

// --- Private ---

void LyricsModel::MaybeLoad() {
    if (!bActive || VideoId.isEmpty() || LoadedFor == VideoId || !LoadingFor.isEmpty() || !Error.isEmpty()) {
        return;
    }
    if (!Backend.Fetch) {
        SetStatus(QStringLiteral("none"));
        return;
    }
    LoadingFor = VideoId;
    const quint64 MyGeneration = ++Generation;
    SetStatus(QStringLiteral("loading"));
    Backend.Fetch(S(VideoId), [this, Self = QPointer<QObject>(this), MyGeneration, Id = VideoId](Result<std::optional<Lyrics::Document>> R) {
        PostToGui(Self, [this, MyGeneration, Id, R = std::move(R)]() mutable {
            if (MyGeneration != Generation) {
                return; // superseded (a newer fetch or a shown document)
            }
            LoadingFor.clear();
            if (Id != VideoId) {
                SetStatus(QStringLiteral("idle"));
                MaybeLoad(); // the track changed while this was in flight: one request for the new one
                return;
            }
            if (!R) {
                SetStatus(QStringLiteral("error"), Q(R.error().Message));
                return;
            }
            if (!R->has_value()) {
                LoadedFor = Id;
                SetStatus(QStringLiteral("none"));
                return;
            }
            Lyrics::Document Fetched = std::move(**R);
            Fetched.VideoId = S(Id);
            ApplyDocument(std::move(Fetched));
        });
    });
}

void LyricsModel::SetStatus(const QString& NewStatus, const QString& NewError) {
    if (NewStatus == Status && NewError == Error) {
        return;
    }
    Status = NewStatus;
    Error = NewError;
    emit statusChanged();
}

void LyricsModel::ClearDocument() {
    ++Generation;
    LoadingFor.clear();
    beginResetModel();
    Doc = {};
    Info.clear();
    Selected.clear();
    endResetModel();
    Attribution.clear();
    SelectAnchor = -1;
    DragStart = -1;
    if (SelectedCount != 0) {
        SelectedCount = 0;
        emit selectionChanged();
    }
    if (OffsetMs != 0) {
        OffsetMs = 0;
        emit offsetChanged();
    }
    UpdateCursor();
}

qint64 LyricsModel::Elapsed() const {
    return ElapsedSource ? ElapsedSource() : Timer.elapsed();
}

qint64 LyricsModel::ReadClock() const {
    return Backend.Clock ? Backend.Clock() : 0;
}

void LyricsModel::UpdateCursor() {
    Lyrics::Cursor Next;
    int NextFillWord = -1;
    qreal NextFill = 0.0;
    if (Doc.bSynced && !Doc.Lines.empty() && Backend.Locate) {
        Next = Backend.Locate(Doc, PositionMs - OffsetMs);
        if (Next.LineIndex >= static_cast<int>(Doc.Lines.size())) {
            Next = {}; // a broken Locate must not index past the lines
        }
    }
    if (Next.LineIndex >= 0) {
        const std::size_t Row = static_cast<std::size_t>(Next.LineIndex);
        const LineInfo& LI = Info[Row];
        if (!Doc.Lines[Row].Words.empty()) {
            NextFillWord = std::min(Next.WordIndex, static_cast<int>(LI.WordEnds.size()) - 1);
            NextFill = std::clamp<qreal>(Next.WordProgress, 0.0, 1.0);
        } else if (!LI.WordEnds.empty()) {
            const float P = std::clamp(Next.LineProgress, 0.0f, 1.0f);
            const auto It = std::lower_bound(LI.WordEnds.begin(), LI.WordEnds.end(), P);
            const std::size_t K = std::min<std::size_t>(static_cast<std::size_t>(It - LI.WordEnds.begin()), LI.WordEnds.size() - 1);
            const float From = K == 0 ? 0.0f : LI.WordEnds[K - 1];
            const float To = LI.WordEnds[K];
            NextFillWord = static_cast<int>(K);
            NextFill = To > From ? std::clamp<qreal>((P - From) / (To - From), 0.0, 1.0) : 1.0;
        }
    }
    const bool bLine = Next.LineIndex != Cursor.LineIndex;
    const bool bWord = NextFillWord != FillWord;
    const bool bProgress = bLine || bWord || Moved(Next.LineProgress, Cursor.LineProgress) || Moved(NextFill, FillProgress);
    const bool bGap = Next.bInGap != Cursor.bInGap || Moved(Next.GapProgress, Cursor.GapProgress);
    Cursor = Next;
    FillWord = NextFillWord;
    FillProgress = NextFill;
    if (bLine) {
        emit cursorChanged();
    }
    if (bWord) {
        emit fillWordChanged();
    }
    if (bProgress) {
        emit progressChanged();
    }
    if (bGap) {
        emit gapChanged();
    }
}

std::pair<int, int> LyricsModel::SelectedBlock() const {
    if (SelectedCount == 0) {
        return {-1, -1};
    }
    int First = -1;
    int Last = -1;
    for (std::size_t R = 0; R < Selected.size(); ++R) {
        if (Selected[R]) {
            if (First < 0) {
                First = static_cast<int>(R);
            }
            Last = static_cast<int>(R);
        }
    }
    return {First, Last};
}

void LyricsModel::SelectBlock(const int First, const int Last) {
    std::vector<char> Flags(Selected.size(), 0);
    if (First >= 0) {
        for (int R = std::max(0, First); R <= std::min(Last, rowCount() - 1); ++R) {
            Flags[static_cast<std::size_t>(R)] = 1;
        }
    }
    SetSelection(Flags);
}

void LyricsModel::SetSelection(const std::vector<char>& Flags) {
    if (Flags.size() != Selected.size()) {
        return;
    }
    int Count = 0;
    bool bChanged = false;
    for (std::size_t R = 0; R < Flags.size(); ++R) {
        Count += Flags[R] ? 1 : 0;
        if ((Flags[R] != 0) != (Selected[R] != 0)) {
            Selected[R] = Flags[R] ? 1 : 0;
            bChanged = true;
            const QModelIndex I = index(static_cast<int>(R));
            emit dataChanged(I, I, {SelectedRole});
        }
    }
    SelectedCount = Count;
    if (bChanged) {
        // Which rows can be picked next follows the block's ends (one signal for the whole list).
        emit dataChanged(index(0), index(static_cast<int>(Selected.size()) - 1), {SelectableRole});
        emit selectionChanged(); // selectedLines depends on which rows, not only how many
    }
}

} // namespace unsignedhx
