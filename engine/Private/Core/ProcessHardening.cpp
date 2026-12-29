#include "engine/Public/Core/ProcessHardening.h"

#include <array>

// The portable half of ProcessHardening: which environment variables redirect loading. The
// mitigations themselves are per platform (Private/Platform/<Platform>/ProcessHardening.cpp, ADR-0251).

namespace unsignedhx {

namespace {
    /** ASCII case-insensitive prefix test (environment names are case-insensitive on Windows). */
    bool StartsWithNoCase(const std::string_view Text, const std::string_view Prefix) {
        if (Text.size() < Prefix.size()) {
            return false;
        }
        for (std::size_t Index = 0; Index < Prefix.size(); ++Index) {
            const auto Upper = [](const char C) { return C >= 'a' && C <= 'z' ? static_cast<char>(C - 'a' + 'A') : C; };
            if (Upper(Text[Index]) != Upper(Prefix[Index])) {
                return false;
            }
        }
        return true;
    }
} // namespace

bool IsLoaderEnvironmentVariable(const std::string_view Name) {
    constexpr std::array<std::string_view, 3> Prefixes = {"QT_", "QML", "WEBVIEW2_"};
    for (const std::string_view Prefix : Prefixes) {
        if (StartsWithNoCase(Name, Prefix)) {
            return true;
        }
    }
    return false;
}

} // namespace unsignedhx
