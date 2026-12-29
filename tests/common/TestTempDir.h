#pragma once
#include <cstdlib>
#include <filesystem>
#include <process.h>
#include <string>
#include <string_view>

namespace unsignedhx::Testing {
    /**
     * @brief A temp folder of this test process's own (ADR-0214): `<home>/tmp/<Name>` inside the
     *        home TestHomeGuard made for this process (removed with it at exit), else
     *        `%TEMP%/<Name>-p<pid>`.
     *
     * ctest runs every gtest case as its own process, in parallel. Fixtures written to one shared
     * temp path (an encoded test tone, say) were read half-written by another process
     * (Mp4Validator.AcceptsTheMediaFoundationEncodedFileAndItStillDecodes: "box size 0").
     *
     * The returned path itself is not created (callers usually want it fresh), but its parent
     * is, so it can be used directly as a file name too (a context cache, a key file).
     */
    inline std::filesystem::path TestTempDir(const std::string_view Name) {
        wchar_t* Home = nullptr;
        std::size_t Length = 0;
        std::filesystem::path Dir;
        if (_wdupenv_s(&Home, &Length, L"YTM_TEST_PROCESS_HOME") == 0 && Home) {
            Dir = std::filesystem::path(Home) / "tmp" / std::string(Name);
            std::free(Home);
        } else {
            Dir = std::filesystem::temp_directory_path() / (std::string(Name) + "-p" + std::to_string(_getpid()));
        }
        std::error_code Ec;
        std::filesystem::create_directories(Dir.parent_path(), Ec);
        return Dir;
    }
} // namespace unsignedhx::Testing
