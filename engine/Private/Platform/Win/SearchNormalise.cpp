#include "engine/Public/Library/SearchEngine.h"

#include <algorithm>
#include <string>

#include <windows.h>

// Windows half of SearchEngine::Normalise (ADR-0251): NFKD, combining marks dropped, then
// invariant linguistic lower-casing. POSIX: Private/Platform/Posix/SearchNormalise.cpp.

namespace unsignedhx {

namespace {
    std::wstring Widen(const std::string_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
        std::wstring Out(static_cast<std::size_t>(Size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
        return Out;
    }

    std::string Narrow(const std::wstring_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    bool IsCombiningMark(const wchar_t C) {
        return (C >= 0x0300 && C <= 0x036F) || (C >= 0x1AB0 && C <= 0x1AFF) || (C >= 0x1DC0 && C <= 0x1DFF) || (C >= 0x20D0 && C <= 0x20FF) ||
               (C >= 0xFE20 && C <= 0xFE2F);
    }

} // namespace

std::string SearchEngine::Normalise(const std::string_view Text) {
    std::wstring Wide = Widen(Text);
    if (Wide.empty()) {
        return {};
    }
    // NFKD decomposes accented letters into base + combining mark (é → e + ◌́), and
    // compatibility forms (ﬁ → fi, full-width → ASCII).
    const int DecomposedSize = NormalizeString(NormalizationKD, Wide.c_str(), static_cast<int>(Wide.size()), nullptr, 0);
    std::wstring Decomposed(static_cast<std::size_t>(std::max(DecomposedSize, 0)), L'\0');
    const int Written = DecomposedSize > 0
        ? NormalizeString(NormalizationKD, Wide.c_str(), static_cast<int>(Wide.size()), Decomposed.data(), DecomposedSize)
        : 0;
    if (Written > 0) {
        Decomposed.resize(static_cast<std::size_t>(Written));
    } else {
        Decomposed = Wide; // invalid UTF-16 sequences: fall back to the raw text
    }
    std::erase_if(Decomposed, IsCombiningMark);
    // Locale-aware linguistic lower-casing (handles non-Latin scripts too).
    const int LowerSize = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING, Decomposed.c_str(),
                                        static_cast<int>(Decomposed.size()), nullptr, 0, nullptr, nullptr, 0);
    std::wstring Lower(static_cast<std::size_t>(std::max(LowerSize, 0)), L'\0');
    if (LowerSize > 0) {
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING, Decomposed.c_str(), static_cast<int>(Decomposed.size()),
                      Lower.data(), LowerSize, nullptr, nullptr, 0);
    } else {
        Lower = Decomposed;
    }
    return Narrow(Lower);
}

} // namespace unsignedhx
