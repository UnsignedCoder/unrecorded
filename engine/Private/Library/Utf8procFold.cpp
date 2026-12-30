#include "engine/Private/Library/Utf8procFold.h"

#include <cstdint>
#include <vector>

#include <utf8proc.h>

// Android's search folding (14.1.4). The NDK's ICU C API starts at API 31 and minSdk is 30
// (ADR-0260), so the Unicode tables come from utf8proc 2.12.0 (docs/DEPENDENCIES.md). Windows
// keeps NormalizeString/LCMapStringEx (Platform/Win/SearchNormalise.cpp); this file is compiled
// there only into the tests that prove both give the same tokens.

namespace unsignedhx::SearchFold {

namespace {
    /** The same ranges Platform/Win/SearchNormalise.cpp drops after NFKD. */
    bool IsCombiningMark(const utf8proc_int32_t C) {
        return (C >= 0x0300 && C <= 0x036F) || (C >= 0x1AB0 && C <= 0x1AFF) || (C >= 0x1DC0 && C <= 0x1DFF) || (C >= 0x20D0 && C <= 0x20FF) ||
               (C >= 0xFE20 && C <= 0xFE2F);
    }

    /** UTF-8 with every invalid byte replaced by U+FFFD, so utf8proc_decompose never refuses it. */
    std::string Sanitise(const std::string_view Text) {
        std::string Out;
        Out.reserve(Text.size());
        const auto* Bytes = reinterpret_cast<const utf8proc_uint8_t*>(Text.data());
        std::size_t Offset = 0;
        while (Offset < Text.size()) {
            utf8proc_int32_t Code = 0;
            const utf8proc_ssize_t Read = utf8proc_iterate(Bytes + Offset, static_cast<utf8proc_ssize_t>(Text.size() - Offset), &Code);
            if (Read > 0) {
                Out.append(Text.substr(Offset, static_cast<std::size_t>(Read)));
                Offset += static_cast<std::size_t>(Read);
            } else {
                Out += "\xEF\xBF\xBD";
                ++Offset;
            }
        }
        return Out;
    }

    void AppendUtf8(std::string& Out, const utf8proc_int32_t Code) {
        utf8proc_uint8_t Buffer[4];
        const utf8proc_ssize_t Written = utf8proc_encode_char(Code, Buffer);
        Out.append(reinterpret_cast<const char*>(Buffer), static_cast<std::size_t>(Written));
    }
} // namespace

std::string FoldWithUtf8proc(const std::string_view Text) {
    if (Text.empty()) {
        return {};
    }
    const std::string Clean = Sanitise(Text);
    const auto* Input = reinterpret_cast<const utf8proc_uint8_t*>(Clean.data());
    const auto InputSize = static_cast<utf8proc_ssize_t>(Clean.size());
    // NFKD: compatibility decomposition plus canonical ordering (é → e + U+0301, ﬁ → fi,
    // full-width → ASCII). utf8proc reports the size it needs when the buffer is too small.
    constexpr utf8proc_option_t Options = static_cast<utf8proc_option_t>(UTF8PROC_COMPAT | UTF8PROC_DECOMPOSE);
    std::vector<utf8proc_int32_t> Decomposed(Clean.size() + 8);
    utf8proc_ssize_t Count = utf8proc_decompose(Input, InputSize, Decomposed.data(), static_cast<utf8proc_ssize_t>(Decomposed.size()), Options);
    if (Count > static_cast<utf8proc_ssize_t>(Decomposed.size())) {
        Decomposed.resize(static_cast<std::size_t>(Count));
        Count = utf8proc_decompose(Input, InputSize, Decomposed.data(), Count, Options);
    }
    if (Count < 0) {
        return Clean; // cannot happen after Sanitise; keep the text rather than drop it
    }
    std::string Out;
    Out.reserve(Clean.size());
    for (utf8proc_ssize_t I = 0; I < Count; ++I) {
        const utf8proc_int32_t Code = Decomposed[static_cast<std::size_t>(I)];
        if (IsCombiningMark(Code)) {
            continue;
        }
        AppendUtf8(Out, utf8proc_tolower(Code));
    }
    return Out;
}

} // namespace unsignedhx::SearchFold
