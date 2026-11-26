#include "engine/Public/Lyrics/LrcParser.h"

#include <algorithm>
#include <optional>

#include "engine/Private/Lyrics/LyricsText.h"

namespace unsignedhx::Lyrics {

namespace {
    using Detail::GapThresholdMs;
    using Detail::SanitizeText;
    using Detail::Trim;
    /** While parsing, times are file time (before [offset:] is folded in). */
    using RawWord = Detail::TimedWord;
    /** While parsing, times are file time (before [offset:] is folded in). */
    using RawLine = Detail::TimedLine;

    /** Reads exactly Min..Max ASCII digits; Max is small enough that the value can't overflow. */
    bool ReadDigits(const std::string_view Text, const std::size_t Min, const std::size_t Max, std::int64_t& Out) {
        if (Text.size() < Min || Text.size() > Max) {
            return false;
        }
        std::int64_t Value = 0;
        for (const char C : Text) {
            if (C < '0' || C > '9') {
                return false;
            }
            Value = Value * 10 + (C - '0');
        }
        Out = Value;
        return true;
    }

    /**
     * `mm:ss`, `mm:ss.f`, `mm:ss.ff`, `mm:ss.fff` or `mm:ss:ff` (inside the brackets). Minutes are
     * at most five digits, so `[99999999:99]` is not a time (it's ignored as a tag) and the
     * largest accepted value (~6e9 ms) is far from int64 overflow; it is clamped to MaxTimeMs.
     */
    std::optional<std::int64_t> ParseStamp(std::string_view Body) {
        Body = Trim(Body);
        const std::size_t Colon = Body.find(':');
        if (Colon == std::string_view::npos) {
            return std::nullopt;
        }
        std::int64_t Minutes = 0;
        if (!ReadDigits(Body.substr(0, Colon), 1, 5, Minutes)) {
            return std::nullopt;
        }
        const std::string_view Rest = Body.substr(Colon + 1);
        const std::size_t Dot = Rest.find_first_of(".:");
        std::int64_t Seconds = 0;
        if (!ReadDigits(Rest.substr(0, Dot), 1, 2, Seconds) || Seconds >= 60) {
            return std::nullopt;
        }
        std::int64_t FractionMs = 0;
        if (Dot != std::string_view::npos) {
            const std::string_view Fraction = Rest.substr(Dot + 1);
            std::int64_t Value = 0;
            if (!ReadDigits(Fraction, 1, 3, Value)) {
                return std::nullopt;
            }
            FractionMs = Fraction.size() == 1 ? Value * 100 : Fraction.size() == 2 ? Value * 10 : Value;
        }
        return std::min(Minutes * 60'000 + Seconds * 1'000 + FractionMs, Limits::MaxTimeMs);
    }

    /** ASCII case-insensitive equality. */
    bool EqualsNoCase(const std::string_view A, const std::string_view B) {
        if (A.size() != B.size()) {
            return false;
        }
        for (std::size_t I = 0; I < A.size(); ++I) {
            const auto Lower = [](const char C) { return C >= 'A' && C <= 'Z' ? static_cast<char>(C - 'A' + 'a') : C; };
            if (Lower(A[I]) != Lower(B[I])) {
                return false;
            }
        }
        return true;
    }

    /** `[key:value]` with a letters-only key, e.g. `[ar:Artist]`, `[offset:+250]`, `[#:comment]`. */
    bool IsMetadataTag(const std::string_view Body, std::string_view& OutKey, std::string_view& OutValue) {
        const std::size_t Colon = Body.find(':');
        if (Colon == std::string_view::npos || Colon == 0) {
            return false;
        }
        const std::string_view Key = Trim(Body.substr(0, Colon));
        if (Key.empty() || Key.size() > 16) {
            return false;
        }
        for (const char C : Key) {
            if (!((C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || C == '#')) {
                return false;
            }
        }
        OutKey = Key;
        OutValue = Trim(Body.substr(Colon + 1));
        return true;
    }

    /** `+250`, `-100`, `250`: at most seven digits, clamped to MaxFileOffsetMs. */
    std::optional<std::int64_t> ParseOffset(std::string_view Value) {
        std::int64_t Sign = 1;
        if (!Value.empty() && (Value.front() == '+' || Value.front() == '-')) {
            Sign = Value.front() == '-' ? -1 : 1;
            Value.remove_prefix(1);
        }
        std::int64_t Magnitude = 0;
        if (!ReadDigits(Trim(Value), 1, 7, Magnitude)) {
            return std::nullopt;
        }
        return std::clamp(Sign * Magnitude, -Limits::MaxFileOffsetMs, Limits::MaxFileOffsetMs);
    }

    /**
     * Splits a line body on `<mm:ss.xx>` stamps. Text before the first stamp is a word starting
     * at LineStartMs. A stamp followed by no text ends the word before it. The body is at most
     * MaxLineBytes and a stamp takes at least 6 bytes, so the word count is bounded here.
     * @param OutTimingValid False when the stamps are out of order or there are more than
     *        MaxWordsPerLine words: the words still give the text, but not the timing.
     * @return False if the body has no word stamps (OutWords is left empty).
     */
    bool SplitWords(const std::string_view Body, const std::int64_t LineStartMs, std::vector<RawWord>& OutWords, std::optional<std::int64_t>& OutLineEnd,
                    bool& OutTimingValid) {
        std::vector<RawWord> Words;
        RawWord Current{.StartMs = LineStartMs};
        bool bAnyStamp = false;
        std::size_t Position = 0;
        while (Position < Body.size()) {
            const std::size_t Open = Body.find('<', Position);
            const std::size_t Close = Open == std::string_view::npos ? std::string_view::npos : Body.find('>', Open);
            std::optional<std::int64_t> Stamp;
            if (Close != std::string_view::npos && Close - Open <= 16) {
                Stamp = ParseStamp(Body.substr(Open + 1, Close - Open - 1));
            }
            if (!Stamp) {
                // Not a word stamp: everything up to (and including) this '<' is text.
                const std::size_t End = Open == std::string_view::npos ? Body.size() : Open + 1;
                Current.Text.append(Body.substr(Position, End - Position));
                Position = End;
                continue;
            }
            Current.Text.append(Body.substr(Position, Open - Position));
            if (!Trim(Current.Text).empty()) {
                Words.push_back(std::move(Current));
            } else if (!Words.empty()) {
                // Spacing between stamps belongs to the word before; an empty word marks its end.
                Words.back().Text.append(Current.Text);
                if (bAnyStamp && !Words.back().ExplicitEndMs) {
                    Words.back().ExplicitEndMs = Current.StartMs;
                }
            }
            Current = RawWord{.StartMs = *Stamp};
            bAnyStamp = true;
            Position = Close + 1;
        }
        if (!bAnyStamp) {
            return false;
        }
        if (!Trim(Current.Text).empty()) {
            Words.push_back(std::move(Current));
        } else {
            if (!Words.empty()) {
                Words.back().Text.append(Current.Text);
            }
            OutLineEnd = Current.StartMs; // trailing stamp: the line's sung end
        }
        if (Words.empty()) {
            return false;
        }
        OutTimingValid = Words.size() <= Limits::MaxWordsPerLine;
        for (std::size_t I = 1; OutTimingValid && I < Words.size(); ++I) {
            // Out-of-order word stamps: keep the line's text, drop its word timing.
            OutTimingValid = Words[I].StartMs >= Words[I - 1].StartMs;
        }
        OutWords = std::move(Words);
        return true;
    }

    /** Shared plain-text path. bDropTags: also skip `[key:value]` lines (an LRC file with no stamps). */
    Document ParseUntimed(const std::string_view Text, const bool bDropTags) {
        Document Doc;
        if (Text.size() > Limits::MaxInputBytes) {
            return Doc;
        }
        int Verse = 0;
        bool bBreak = false;
        std::size_t SourceLines = 0;
        std::size_t Position = 0;
        while (Position <= Text.size() && SourceLines < Limits::MaxSourceLines && Doc.Lines.size() < Limits::MaxLines) {
            const std::size_t End = Text.find_first_of("\r\n", Position);
            const std::string_view Raw = Text.substr(Position, End == std::string_view::npos ? std::string_view::npos : End - Position);
            Position = End == std::string_view::npos ? Text.size() + 1 : End + ((Text[End] == '\r' && End + 1 < Text.size() && Text[End + 1] == '\n') ? 2 : 1);
            ++SourceLines;
            const std::string Clean = SanitizeText(Raw, Limits::MaxLineBytes);
            const std::string_view Body = Trim(Clean);
            if (Body.empty()) {
                bBreak = true;
                continue;
            }
            if (bDropTags && Body.front() == '[' && Body.back() == ']') {
                std::string_view Key;
                std::string_view Value;
                if (IsMetadataTag(Body.substr(1, Body.size() - 2), Key, Value)) {
                    continue;
                }
            }
            if (bBreak && !Doc.Lines.empty()) {
                ++Verse;
            }
            bBreak = false;
            Doc.Lines.push_back(Line{.Text = std::string(Body), .Verse = Verse});
        }
        return Doc;
    }
} // namespace

Document ParsePlain(const std::string_view Text) {
    return ParseUntimed(Text, false);
}

Document ParseLrc(const std::string_view Text, std::int64_t TrackDurationMs) {
    if (Text.size() > Limits::MaxInputBytes) {
        return Document{};
    }
    TrackDurationMs = std::clamp<std::int64_t>(TrackDurationMs, 0, Limits::MaxTimeMs);

    std::vector<RawLine> Raw;
    std::int64_t FileOffsetMs = 0;
    bool bBreakPending = false;
    std::size_t SourceLines = 0;
    std::size_t Position = 0;
    while (Position <= Text.size() && SourceLines < Limits::MaxSourceLines && Raw.size() < Limits::MaxLines) {
        const std::size_t End = Text.find_first_of("\r\n", Position);
        const std::string_view Source = Text.substr(Position, End == std::string_view::npos ? std::string_view::npos : End - Position);
        Position = End == std::string_view::npos ? Text.size() + 1 : End + ((Text[End] == '\r' && End + 1 < Text.size() && Text[End + 1] == '\n') ? 2 : 1);
        ++SourceLines;

        // Sanitise first: what follows only ever sees valid UTF-8 without control characters.
        const std::string Clean = SanitizeText(Source, Limits::MaxLineBytes);
        std::string_view Rest = Trim(Clean);
        std::vector<std::int64_t> Stamps;
        bool bMetadata = false;
        while (!Rest.empty() && Rest.front() == '[') {
            const std::size_t Close = Rest.find(']');
            if (Close == std::string_view::npos) {
                break;
            }
            const std::string_view Body = Rest.substr(1, Close - 1);
            if (const std::optional<std::int64_t> Stamp = ParseStamp(Body)) {
                if (Stamps.size() < Limits::MaxTimestampsPerLine) {
                    Stamps.push_back(*Stamp);
                }
                Rest = Trim(Rest.substr(Close + 1));
                continue;
            }
            std::string_view Key;
            std::string_view Value;
            if (Stamps.empty() && IsMetadataTag(Body, Key, Value)) {
                if (EqualsNoCase(Key, "offset")) {
                    if (const std::optional<std::int64_t> Offset = ParseOffset(Value)) {
                        FileOffsetMs = *Offset;
                    }
                }
                bMetadata = true;
            }
            break; // a tag that isn't a stamp ends the stamp run; the rest is text
        }
        if (Stamps.empty()) {
            if (!bMetadata && Rest.empty()) {
                bBreakPending = true;
            }
            continue; // metadata, a blank line, or untimed text in a timed file
        }

        RawLine Base;
        std::optional<std::int64_t> TrailingEnd;
        std::vector<RawWord> Words;
        bool bTimingValid = false;
        if (SplitWords(Rest, Stamps.front(), Words, TrailingEnd, bTimingValid)) {
            // Display text is the words joined, so the view can lay words out and match the line.
            std::string& FirstText = Words.front().Text;
            FirstText.erase(0, std::min(FirstText.find_first_not_of(" \t"), FirstText.size()));
            const std::size_t LastNonSpace = Words.back().Text.find_last_not_of(" \t");
            Words.back().Text.resize(LastNonSpace == std::string::npos ? 0 : LastNonSpace + 1);
            for (const RawWord& W : Words) {
                Base.Text += W.Text;
            }
            if (bTimingValid) {
                Base.Words = std::move(Words);
                Base.ExplicitEndMs = TrailingEnd;
            }
        } else {
            Base.Text = std::string(Rest);
        }
        Base.bMarker = Detail::IsInstrumentalText(Base.Text);
        Base.bBreakBefore = bBreakPending;
        bBreakPending = false;

        for (const std::int64_t Stamp : Stamps) {
            if (Raw.size() >= Limits::MaxLines) {
                break;
            }
            // A repeated line ([00:10][01:40]Chorus) reuses its word timing, shifted.
            const std::int64_t Shift = Stamp - Stamps.front();
            RawLine Copy = Base;
            Copy.StartMs = Stamp;
            for (RawWord& W : Copy.Words) {
                W.StartMs += Shift;
                if (W.ExplicitEndMs) {
                    *W.ExplicitEndMs += Shift;
                }
            }
            if (Copy.ExplicitEndMs) {
                *Copy.ExplicitEndMs += Shift;
            }
            Raw.push_back(std::move(Copy));
        }
    }

    if (Raw.empty()) {
        // No usable stamp anywhere: plain lyrics (metadata tags dropped).
        return ParseUntimed(Text, true);
    }

    // Fold [offset:] in (positive = lyrics earlier) and keep every time inside 0..MaxTimeMs.
    const auto Fold = [FileOffsetMs](const std::int64_t T) { return std::clamp<std::int64_t>(T - FileOffsetMs, 0, Limits::MaxTimeMs); };
    for (RawLine& L : Raw) {
        L.StartMs = Fold(L.StartMs);
        if (L.ExplicitEndMs) {
            L.ExplicitEndMs = Fold(*L.ExplicitEndMs);
        }
        for (RawWord& W : L.Words) {
            W.StartMs = Fold(W.StartMs);
            if (W.ExplicitEndMs) {
                W.ExplicitEndMs = Fold(*W.ExplicitEndMs);
            }
        }
    }
    return Detail::AssembleTimed(std::move(Raw), TrackDurationMs);
}

Document Detail::AssembleTimed(std::vector<TimedLine> Raw, std::int64_t TrackDurationMs) {
    TrackDurationMs = std::clamp<std::int64_t>(TrackDurationMs, 0, Limits::MaxTimeMs);
    // Callers fold their times in already; clamp again so no source can hand us a wild value.
    const auto Clamp = [](const std::int64_t T) { return std::clamp<std::int64_t>(T, 0, Limits::MaxTimeMs); };
    for (TimedLine& L : Raw) {
        L.StartMs = Clamp(L.StartMs);
        if (L.ExplicitEndMs) {
            L.ExplicitEndMs = Clamp(*L.ExplicitEndMs);
        }
        for (TimedWord& W : L.Words) {
            W.StartMs = Clamp(W.StartMs);
            if (W.ExplicitEndMs) {
                W.ExplicitEndMs = Clamp(*W.ExplicitEndMs);
            }
        }
    }
    std::stable_sort(Raw.begin(), Raw.end(), [](const TimedLine& A, const TimedLine& B) { return A.StartMs < B.StartMs; });

    // Markers (empty / music-note lines) end the line before them and break the verse.
    Document Doc;
    Doc.bSynced = true;
    std::vector<std::optional<std::int64_t>> ExplicitEnds;
    std::vector<bool> Breaks;
    bool bBreakNext = false;
    for (TimedLine& L : Raw) {
        if (Doc.Lines.size() >= Limits::MaxLines) {
            break;
        }
        if (L.bMarker) {
            if (!Doc.Lines.empty() && !ExplicitEnds.back()) {
                ExplicitEnds.back() = L.StartMs;
            }
            bBreakNext = true;
            continue;
        }
        Line Out;
        Out.StartMs = L.StartMs;
        Out.Text = std::move(L.Text);
        Out.Words.reserve(L.Words.size());
        for (TimedWord& W : L.Words) {
            Out.Words.push_back(Word{.StartMs = W.StartMs, .EndMs = W.ExplicitEndMs.value_or(-1), .Text = std::move(W.Text)});
        }
        ExplicitEnds.push_back(L.ExplicitEndMs);
        Breaks.push_back(bBreakNext || L.bBreakBefore);
        bBreakNext = false;
        Doc.Lines.push_back(std::move(Out));
    }

    for (std::size_t I = 0; I < Doc.Lines.size(); ++I) {
        Line& L = Doc.Lines[I];
        std::int64_t End = 0;
        if (I + 1 < Doc.Lines.size()) {
            End = Doc.Lines[I + 1].StartMs;
        } else {
            End = TrackDurationMs > L.StartMs ? TrackDurationMs : SaturatingAdd(L.StartMs, LineHoldMs);
        }
        if (ExplicitEnds[I]) {
            End = std::min(End, *ExplicitEnds[I]);
        }
        L.EndMs = std::max(End, L.StartMs);

        // Words live inside their line: starts clamped in, each ends at the next one's start.
        for (std::size_t K = 0; K < L.Words.size(); ++K) {
            Word& W = L.Words[K];
            W.StartMs = std::clamp(W.StartMs, L.StartMs, L.EndMs);
            const std::int64_t Next = K + 1 < L.Words.size() ? std::clamp(L.Words[K + 1].StartMs, L.StartMs, L.EndMs) : L.EndMs;
            const std::int64_t Limit = std::max(Next, W.StartMs);
            W.EndMs = W.EndMs < 0 ? Limit : std::clamp(W.EndMs, W.StartMs, Limit);
        }
        if (!L.Words.empty()) {
            Doc.bWordTimed = true;
        }
    }

    int Verse = 0;
    for (std::size_t I = 0; I < Doc.Lines.size(); ++I) {
        if (I > 0 && (Breaks[I] || Doc.Lines[I].StartMs - EffectiveEnd(Doc.Lines, I - 1) > GapThresholdMs)) {
            ++Verse;
        }
        Doc.Lines[I].Verse = Verse;
    }
    return Doc;
}

} // namespace unsignedhx::Lyrics
