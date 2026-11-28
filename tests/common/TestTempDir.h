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
     */
    inline std::filesystem::path TestTempDir(const std::string_view Name) {
        wchar_t* Home = nullptr;
        std::size_t Length = 0;
        if (_wdupenv_s(&Home, &Length, L"YTM_TEST_PROCESS_HOME") == 0 && Home) {
            std::filesystem::path Dir = std::filesystem::path(Home) / "tmp" / std::string(Name);
            std::free(Home);
            return Dir;
        }
        return std::filesystem::temp_directory_path() / (std::string(Name) + "-p" + std::to_string(_getpid()));
    }
} // namespace unsignedhx::Testing
