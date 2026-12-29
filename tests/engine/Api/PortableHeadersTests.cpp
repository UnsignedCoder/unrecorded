// ADR-0251/ADR-0265: every public engine header outside engine/Public/Platform/Win is portable.
// No Windows types or wide strings: wchar_t is 4 bytes on Android, and a header that names a Win32
// type can't be included there. UTF-8 std::string and std::filesystem::path are the portable
// forms. This reads the headers, so a regression fails here on Windows before an Android build
// ever sees it.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {
    std::string ReadAll(const std::filesystem::path& Path) {
        std::ifstream In(Path, std::ios::binary);
        std::stringstream Text;
        Text << In.rdbuf();
        return Text.str();
    }

    /** The source with // and block comments blanked, so docs may still name Win32 calls. */
    std::string WithoutComments(const std::string& Source) {
        std::string Out = Source;
        for (std::size_t I = 0; I + 1 < Out.size(); ++I) {
            if (Out[I] == '"') { // skip string literals
                for (++I; I < Out.size() && Out[I] != '"' && Out[I] != '\n'; ++I) {
                    if (Out[I] == '\\') {
                        ++I;
                    }
                }
            } else if (Out[I] == '/' && Out[I + 1] == '/') {
                for (; I < Out.size() && Out[I] != '\n'; ++I) {
                    Out[I] = ' ';
                }
            } else if (Out[I] == '/' && Out[I + 1] == '*') {
                for (; I + 1 < Out.size() && !(Out[I] == '*' && Out[I + 1] == '/'); ++I) {
                    if (Out[I] != '\n') {
                        Out[I] = ' ';
                    }
                }
                if (I + 1 < Out.size()) {
                    Out[I] = Out[I + 1] = ' ';
                }
            }
        }
        return Out;
    }
} // namespace

TEST(PortableHeaders, PublicEngineHeadersHaveNoWindowsTypes) {
    const std::filesystem::path Public = std::filesystem::path(YTM_ENGINE_SOURCE_DIR) / "Public";
    ASSERT_TRUE(std::filesystem::is_directory(Public));
    const std::filesystem::path WinOnly = Public / "Platform" / "Win";
    // Wide strings and characters, and the Windows headers and types that would come with them.
    const std::regex Forbidden(R"(\bwchar_t\b|\bstd::wstring|\bstd::wstring_view\b|(^|[^A-Za-z0-9_])L["']|<windows\.h>|\bHANDLE\b|\bHWND\b|\bDWORD\b|\bHRESULT\b|\bLPCWSTR\b|\bBOOL\b)");
    int Checked = 0;
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(Public)) {
        if (!Entry.is_regular_file() || Entry.path().extension() != ".h") {
            continue;
        }
        const auto Relative = Entry.path().lexically_relative(WinOnly);
        if (!Relative.empty() && *Relative.begin() != "..") {
            continue; // Windows-only modules keep their wide APIs (ADR-0265)
        }
        ++Checked;
        std::istringstream Lines(WithoutComments(ReadAll(Entry.path())));
        std::string Line;
        int LineNo = 0;
        while (std::getline(Lines, Line)) {
            ++LineNo;
            if (std::smatch Match; std::regex_search(Line, Match, Forbidden)) {
                ADD_FAILURE() << Entry.path().lexically_relative(Public).generic_string() << ":" << LineNo << " uses '" << Match.str()
                              << "'; take UTF-8 std::string / std::filesystem::path, or move a Windows-only header to Public/Platform/Win";
            }
        }
    }
    EXPECT_GT(Checked, 50) << "the header walk found too few headers; check YTM_ENGINE_SOURCE_DIR";
}
