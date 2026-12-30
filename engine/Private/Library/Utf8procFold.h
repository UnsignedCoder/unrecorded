#pragma once
#include <string>
#include <string_view>

namespace unsignedhx::SearchFold {
    /**
     * @brief Search folding through utf8proc (14.1.4, ADR-0260): NFKD, the combining-mark ranges
     *        the Windows path drops, then simple lower-casing per code point. Written to give the
     *        same output as Platform/Win/SearchNormalise.cpp (NormalizeString NFKD plus
     *        LCMapStringEx LCMAP_LOWERCASE); SearchFoldParityTests compares the two on Windows.
     *
     * Invalid UTF-8 never fails the fold: each byte that doesn't start a valid sequence becomes
     * U+FFFD, as MultiByteToWideChar does on the Windows side.
     *
     * @param Text UTF-8 text (a title, an artist, a query).
     * @return The folded UTF-8 text.
     */
    std::string FoldWithUtf8proc(std::string_view Text);
} // namespace unsignedhx::SearchFold
