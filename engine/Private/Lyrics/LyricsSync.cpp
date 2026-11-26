#include <algorithm>

#include "engine/Private/Lyrics/LyricsText.h"
#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx::Lyrics {

namespace {
    /** Keeps any time (even from a corrupt document) in a range where differences can't overflow. */
    std::int64_t Bound(const std::int64_t T) {
        return std::clamp<std::int64_t>(T, -Limits::MaxTimeMs, 2 * Limits::MaxTimeMs);
    }

    /** 0..1 through [Start, End); 1 for an empty or inverted span that has started. */
    float Fraction(std::int64_t Position, std::int64_t Start, std::int64_t End) {
        Position = Bound(Position);
        Start = Bound(Start);
        End = Bound(End);
        if (End <= Start) {
            return Position >= Start ? 1.0f : 0.0f;
        }
        const double Value = static_cast<double>(Position - Start) / static_cast<double>(End - Start);
        return static_cast<float>(std::clamp(Value, 0.0, 1.0));
    }
} // namespace

Cursor Locate(const Document& Doc, const std::int64_t PositionMs) {
    Cursor Out;
    if (!Doc.bSynced || Doc.Lines.empty()) {
        return Out;
    }
    // Positive OffsetMs = lyrics later: the lyric for track time T shows at T + OffsetMs. The
    // clamps keep a hostile or corrupt document from overflowing anything.
    const std::int64_t Offset = std::clamp<std::int64_t>(Doc.OffsetMs, -Limits::MaxFileOffsetMs, Limits::MaxFileOffsetMs);
    const std::int64_t Position = Bound(Detail::SaturatingAdd(PositionMs, -Offset));

    const std::vector<Line>& Lines = Doc.Lines;
    const auto After = std::upper_bound(Lines.begin(), Lines.end(), Position, [](const std::int64_t P, const Line& L) { return P < L.StartMs; });
    if (After == Lines.begin()) {
        // Before the first line: a long intro is a gap too (the dots fill towards the first line).
        const std::int64_t First = Lines.front().StartMs;
        if (First > Detail::GapThresholdMs && Position >= 0) {
            Out.bInGap = true;
            Out.GapProgress = Fraction(Position, 0, First);
        }
        return Out;
    }
    const auto Index = static_cast<std::size_t>(std::distance(Lines.begin(), After) - 1);
    const Line& Active = Lines[Index];
    const std::int64_t SungEnd = Detail::EffectiveEnd(Lines, Index);
    Out.LineIndex = static_cast<int>(Index);
    Out.LineProgress = Fraction(Position, Active.StartMs, SungEnd);

    if (!Active.Words.empty()) {
        const auto WordAfter =
            std::upper_bound(Active.Words.begin(), Active.Words.end(), Position, [](const std::int64_t P, const Word& W) { return P < W.StartMs; });
        if (WordAfter == Active.Words.begin()) {
            Out.WordIndex = 0; // the line has started but its first word hasn't
            Out.WordProgress = 0.0f;
        } else {
            const auto WordIndex = static_cast<std::size_t>(std::distance(Active.Words.begin(), WordAfter) - 1);
            const Word& W = Active.Words[WordIndex];
            Out.WordIndex = static_cast<int>(WordIndex);
            Out.WordProgress = Fraction(Position, W.StartMs, W.EndMs);
        }
    }

    // Between this line's sung end and the next line: a gap if that stretch is long enough. After
    // the last line nothing is coming, so there is no gap indicator (the outro just plays).
    if (Index + 1 < Lines.size()) {
        const std::int64_t NextStart = Lines[Index + 1].StartMs;
        if (Bound(NextStart) - Bound(SungEnd) > Detail::GapThresholdMs && Position >= SungEnd) {
            Out.bInGap = true;
            Out.GapProgress = Fraction(Position, SungEnd, NextStart);
        }
    }
    return Out;
}

} // namespace unsignedhx::Lyrics
