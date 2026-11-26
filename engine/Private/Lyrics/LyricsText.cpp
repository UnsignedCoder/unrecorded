#include "engine/Private/Lyrics/LyricsText.h"

#include <algorithm>
#include <limits>

namespace unsignedhx::Lyrics::Detail {

bool IsInstrumentalText(const std::string_view Text) {
    std::size_t Index = 0;
    while (Index < Text.size()) {
        const auto Byte = static_cast<unsigned char>(Text[Index]);
        if (Byte == ' ' || Byte == '\t' || Byte == '\r' || Byte == '\n') {
            ++Index;
            continue;
        }
        // U+2669..U+266C (quarter, eighth, beamed eighth and sixteenth notes) are E2 99 A9..AC.
        if (Byte == 0xE2 && Index + 2 < Text.size() && static_cast<unsigned char>(Text[Index + 1]) == 0x99) {
            const auto Last = static_cast<unsigned char>(Text[Index + 2]);
            if (Last >= 0xA9 && Last <= 0xAC) {
                Index += 3;
                continue;
            }
        }
        return false;
    }
    return true;
}

std::int64_t EffectiveEnd(const std::vector<Line>& Lines, const std::size_t Index) {
    const Line& Current = Lines[Index];
    if (IsInstrumentalText(Current.Text)) {
        return Current.StartMs;
    }
    std::int64_t End = std::max(Current.EndMs, Current.StartMs);
    const bool bHasNext = Index + 1 < Lines.size();
    if (!bHasNext || End >= Lines[Index + 1].StartMs) {
        // No explicit end: the line "holds" until the next one, but nobody sings one line for a
        // minute. Past the hold it is long past, which is what lets a long stretch read as a gap.
        End = std::min(End, SaturatingAdd(Current.StartMs, LineHoldMs));
    }
    return End;
}

std::string SanitizeText(const std::string_view Text, const std::size_t MaxBytes) {
    std::string Out;
    Out.reserve(std::min(Text.size(), MaxBytes));
    std::size_t Index = 0;
    if (Text.starts_with("\xEF\xBB\xBF")) {
        Index = 3;
    }
    const auto Append = [&](const std::string_view Bytes) {
        if (Out.size() + Bytes.size() > MaxBytes) {
            return false;
        }
        Out.append(Bytes);
        return true;
    };
    constexpr std::string_view Replacement = "\xEF\xBF\xBD";
    while (Index < Text.size()) {
        const auto Lead = static_cast<unsigned char>(Text[Index]);
        if (Lead < 0x80) {
            ++Index;
            if (Lead == '\t') {
                if (!Append(" ")) {
                    break;
                }
            } else if (Lead >= 0x20 && Lead != 0x7F) {
                if (!Append(std::string_view(&Text[Index - 1], 1))) {
                    break;
                }
            }
            continue;
        }
        // Strict UTF-8 (RFC 3629): no overlongs, no surrogates, nothing above U+10FFFF.
        std::size_t Length = 0;
        std::uint32_t CodePoint = 0;
        std::uint32_t Minimum = 0;
        if (Lead >= 0xC2 && Lead <= 0xDF) {
            Length = 2;
            CodePoint = Lead & 0x1Fu;
            Minimum = 0x80;
        } else if (Lead >= 0xE0 && Lead <= 0xEF) {
            Length = 3;
            CodePoint = Lead & 0x0Fu;
            Minimum = 0x800;
        } else if (Lead >= 0xF0 && Lead <= 0xF4) {
            Length = 4;
            CodePoint = Lead & 0x07u;
            Minimum = 0x10000;
        }
        bool bValid = Length != 0 && Index + Length <= Text.size();
        for (std::size_t K = 1; bValid && K < Length; ++K) {
            const auto Next = static_cast<unsigned char>(Text[Index + K]);
            if ((Next & 0xC0u) != 0x80u) {
                bValid = false;
                break;
            }
            CodePoint = (CodePoint << 6) | (Next & 0x3Fu);
        }
        bValid = bValid && CodePoint >= Minimum && CodePoint <= 0x10FFFF && (CodePoint < 0xD800 || CodePoint > 0xDFFF);
        // C1 controls (U+0080..U+009F) and the line/paragraph separators are dropped like C0 ones.
        const bool bControl = bValid && (CodePoint <= 0x9F || CodePoint == 0x2028 || CodePoint == 0x2029 || CodePoint == 0xFEFF);
        if (!bValid) {
            ++Index;
            if (!Append(Replacement)) {
                break;
            }
            continue;
        }
        if (!bControl && !Append(Text.substr(Index, Length))) {
            break;
        }
        Index += Length;
    }
    return Out;
}

std::string_view Trim(std::string_view Text) {
    constexpr std::string_view Space = " \t\r\n";
    const std::size_t First = Text.find_first_not_of(Space);
    if (First == std::string_view::npos) {
        return {};
    }
    const std::size_t Last = Text.find_last_not_of(Space);
    return Text.substr(First, Last - First + 1);
}

std::int64_t SaturatingAdd(const std::int64_t A, const std::int64_t B) {
    constexpr std::int64_t Max = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t Min = std::numeric_limits<std::int64_t>::min();
    if (B > 0 && A > Max - B) {
        return Max;
    }
    if (B < 0 && A < Min - B) {
        return Min;
    }
    return A + B;
}

} // namespace unsignedhx::Lyrics::Detail
