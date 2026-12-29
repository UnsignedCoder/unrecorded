#include "engine/Public/Mcp/OutputSanitizer.h"

#include <algorithm>
#include <cstdint>

namespace unsignedhx::Mcp {

namespace {
    constexpr char32_t Replacement = 0xFFFD;

    /** Decodes one UTF-8 code point at Text[Pos], advancing Pos. Invalid sequences yield U+FFFD and advance one byte. */
    char32_t Decode(const std::string_view Text, std::size_t& Pos) {
        const auto Byte = [&](std::size_t I) { return static_cast<std::uint8_t>(Text[I]); };
        const std::uint8_t Lead = Byte(Pos);
        if (Lead < 0x80) {
            ++Pos;
            return Lead;
        }
        std::size_t Length = 0;
        char32_t Cp = 0;
        char32_t Min = 0;
        if ((Lead & 0xE0) == 0xC0) { Length = 2; Cp = Lead & 0x1F; Min = 0x80; }
        else if ((Lead & 0xF0) == 0xE0) { Length = 3; Cp = Lead & 0x0F; Min = 0x800; }
        else if ((Lead & 0xF8) == 0xF0) { Length = 4; Cp = Lead & 0x07; Min = 0x10000; }
        else { ++Pos; return Replacement; }
        if (Pos + Length > Text.size()) {
            ++Pos;
            return Replacement;
        }
        for (std::size_t I = 1; I < Length; ++I) {
            const std::uint8_t Next = Byte(Pos + I);
            if ((Next & 0xC0) != 0x80) {
                ++Pos;
                return Replacement;
            }
            Cp = (Cp << 6) | (Next & 0x3F);
        }
        if (Cp < Min || Cp > 0x10FFFF || (Cp >= 0xD800 && Cp <= 0xDFFF)) {
            ++Pos;
            return Replacement; // overlong, out of range or a surrogate
        }
        Pos += Length;
        return Cp;
    }

    void Encode(const char32_t Cp, std::string& Out) {
        if (Cp < 0x80) {
            Out += static_cast<char>(Cp);
        } else if (Cp < 0x800) {
            Out += static_cast<char>(0xC0 | (Cp >> 6));
            Out += static_cast<char>(0x80 | (Cp & 0x3F));
        } else if (Cp < 0x10000) {
            Out += static_cast<char>(0xE0 | (Cp >> 12));
            Out += static_cast<char>(0x80 | ((Cp >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (Cp & 0x3F));
        } else {
            Out += static_cast<char>(0xF0 | (Cp >> 18));
            Out += static_cast<char>(0x80 | ((Cp >> 12) & 0x3F));
            Out += static_cast<char>(0x80 | ((Cp >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (Cp & 0x3F));
        }
    }

    bool IsWhitespace(const char32_t Cp) {
        return Cp == ' ' || Cp == '\t' || Cp == '\n' || Cp == '\r' || Cp == 0x0B || Cp == 0x0C || Cp == 0x85 || Cp == 0xA0 ||
               Cp == 0x1680 || (Cp >= 0x2000 && Cp <= 0x200A) || Cp == 0x2028 || Cp == 0x2029 || Cp == 0x202F || Cp == 0x205F || Cp == 0x3000;
    }

} // namespace

bool IsInvisibleOrHostile(const char32_t Cp) {
    if (Cp < 0x20 || (Cp >= 0x7F && Cp <= 0x9F)) {
        return true; // C0 / DEL / C1 (whitespace among them is handled before this)
    }
    return Cp == 0x00AD || Cp == 0x061C || Cp == 0x180E || (Cp >= 0x200B && Cp <= 0x200F) || (Cp >= 0x202A && Cp <= 0x202E) ||
           (Cp >= 0x2060 && Cp <= 0x2069) || Cp == 0xFEFF || (Cp >= 0xFFF9 && Cp <= 0xFFFB) ||
           (Cp >= 0xFE00 && Cp <= 0xFE0F) ||                                  // variation selectors (byte smuggling)
           (Cp >= 0xE0000 && Cp <= 0xE007F) || (Cp >= 0xE0100 && Cp <= 0xE01EF) ||
           (Cp >= 0xE000 && Cp <= 0xF8FF) || Cp >= 0xF0000 ||                 // private use
           (Cp >= 0xFDD0 && Cp <= 0xFDEF) || (Cp & 0xFFFE) == 0xFFFE;         // noncharacters
}

std::string SanitizeText(const std::string_view Text, const std::size_t MaxChars) {
    std::string Out;
    Out.reserve(std::min<std::size_t>(Text.size(), MaxChars * 4 + 3));
    std::size_t Count = 0;
    bool bPendingSpace = false;
    std::size_t Pos = 0;
    while (Pos < Text.size()) {
        const char32_t Cp = Decode(Text, Pos);
        if (IsWhitespace(Cp)) {
            bPendingSpace = Count > 0;
            continue;
        }
        if (IsInvisibleOrHostile(Cp)) {
            continue;
        }
        const std::size_t Needed = bPendingSpace ? 2 : 1;
        if (Count + Needed > MaxChars) {
            Out += "\xE2\x80\xA6"; // …
            return Out;
        }
        if (bPendingSpace) {
            Out += ' ';
            ++Count;
            bPendingSpace = false;
        }
        Encode(Cp, Out);
        ++Count;
    }
    return Out;
}

bool IsVideoId(const std::string_view Id) {
    return Id.size() == 11 && std::ranges::all_of(Id, [](const char C) {
               return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_' || C == '-';
           });
}

bool IsArtistId(const std::string_view Id) {
    return Id.size() == 24 && Id.starts_with("UC") && std::ranges::all_of(Id.substr(2), [](const char C) {
               return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '_' || C == '-';
           });
}

bool IsPlainQuery(const std::string_view Query) {
    std::size_t Count = 0;
    std::size_t Pos = 0;
    bool bVisible = false;
    while (Pos < Query.size()) {
        const char32_t Cp = Decode(Query, Pos);
        if (Cp == Replacement || (IsInvisibleOrHostile(Cp) && Cp != ' ') || (IsWhitespace(Cp) && Cp != ' ')) {
            return false;
        }
        bVisible = bVisible || Cp != ' ';
        if (++Count > MaxQueryChars) {
            return false;
        }
    }
    return bVisible;
}

} // namespace unsignedhx::Mcp
