#include "engine/Public/Diagnostics/DiagnosticBundle.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <fstream>
#include <span>
#include <sstream>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Diagnostics/ZipWriter.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace unsignedhx {

namespace {
    /** Whole file as bytes ("" if unreadable). Logs are opened shared, so the live ytm.log works. */
    std::string ReadAll(const std::filesystem::path& Path) {
        std::ifstream In(Path, std::ios::binary);
        if (!In) {
            return {};
        }
        std::stringstream Out;
        Out << In.rdbuf();
        return Out.str();
    }

    /** ytm.log first, then ytm.1.log, ytm.2.log, ... (older). */
    std::vector<std::filesystem::path> LogFiles(const std::filesystem::path& Dir) {
        std::vector<std::pair<int, std::filesystem::path>> Found;
        std::error_code Ec;
        FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry& Entry) {
            const std::string Name = FsNoThrow::ToUtf8(Entry.path().filename());
            if (!Entry.is_regular_file(Ec) || !Name.starts_with("ytm.") || !Name.ends_with(".log")) {
                return;
            }
            const std::string Middle = Name.substr(3, Name.size() - 7); // "" for ytm.log, ".N" for ytm.N.log
            if (Middle.empty()) {
                Found.emplace_back(0, Entry.path());
            } else if (Middle.size() >= 2 && Middle.size() <= 3 && Middle.front() == '.' &&
                       std::ranges::all_of(Middle.substr(1), [](char C) { return C >= '0' && C <= '9'; })) {
                Found.emplace_back(std::stoi(Middle.substr(1)), Entry.path());
            }
        });
        std::ranges::sort(Found);
        std::vector<std::filesystem::path> Out;
        for (auto& [Index, Path] : Found) {
            Out.push_back(std::move(Path));
        }
        return Out;
    }

    /** crash-*.txt, newest first (the names sort by time). */
    std::vector<std::filesystem::path> CrashReports(const std::filesystem::path& Dir) {
        std::vector<std::filesystem::path> Out;
        std::error_code Ec;
        FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry& Entry) {
            const std::string Name = FsNoThrow::ToUtf8(Entry.path().filename());
            if (Entry.is_regular_file(Ec) && Name.starts_with("crash-") && Name.ends_with(".txt")) {
                Out.push_back(Entry.path());
            }
        });
        std::ranges::sort(Out, std::greater<>());
        if (Out.size() > DiagnosticBundle::MaxCrashReports) {
            Out.resize(DiagnosticBundle::MaxCrashReports);
        }
        return Out;
    }
} // namespace

std::string DiagnosticBundle::Tail(const std::string_view Text, const std::size_t MaxBytes) {
    if (Text.size() <= MaxBytes) {
        return std::string(Text);
    }
    std::size_t Begin = Text.size() - MaxBytes;
    if (Begin > 0 && Text[Begin - 1] != '\n') {
        const std::size_t NextLine = Text.find('\n', Begin);
        Begin = NextLine == std::string_view::npos ? Text.size() : NextLine + 1;
    }
    return std::format("[... {} earlier bytes not included ...]\n", Begin) + std::string(Text.substr(Begin));
}

std::string DiagnosticBundle::OperatingSystem() {
#ifdef _WIN32
    // GetVersionEx reports 6.2 to unmanifested callers; RtlGetVersion always tells the truth.
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW Info{sizeof(OSVERSIONINFOW)};
    if (const HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll"); Ntdll) {
        if (const auto RtlGetVersion = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(Ntdll, "RtlGetVersion")));
            RtlGetVersion && RtlGetVersion(&Info) == 0) {
            return std::format("Windows {}.{}.{}", Info.dwMajorVersion, Info.dwMinorVersion, Info.dwBuildNumber);
        }
    }
    return "Windows (version unknown)";
#else
    return "non-Windows";
#endif
}

Result<std::filesystem::path> DiagnosticBundle::Write(const Request& In) {
    std::error_code Ec;
    if (In.OutputFolder.empty() || !std::filesystem::is_directory(In.OutputFolder, Ec)) {
        return MakeError(ErrorCode::InvalidArgument, "the chosen folder doesn't exist");
    }
    const std::time_t Seconds = std::chrono::system_clock::to_time_t(In.Now);
    std::tm Local{};
#ifdef _WIN32
    localtime_s(&Local, &Seconds);
#else
    localtime_r(&Seconds, &Local);
#endif
    const auto DosTime = static_cast<std::uint16_t>((Local.tm_hour << 11) | (Local.tm_min << 5) | (Local.tm_sec / 2));
    const auto DosDate = static_cast<std::uint16_t>(((std::max(Local.tm_year, 80) - 80) << 9) | ((Local.tm_mon + 1) << 5) | Local.tm_mday);
    const std::string Stamp = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}", Local.tm_year + 1900, Local.tm_mon + 1, Local.tm_mday, Local.tm_hour,
                                          Local.tm_min, Local.tm_sec);

    const BundleRedactor Redactor(In.Redaction);
    ZipWriter Zip(DosTime, DosDate);
    std::vector<std::string> Included;

    std::string About;
    for (const auto& [Label, Value] : In.About) {
        About += Label + ": " + Value + "\n";
    }
    About += "Bundle made: " + Stamp + "\n\nSettings\n--------\n" + In.SettingsSummary + "\n";
    if (Result<void> Added = Zip.Add("about.txt", Redactor.Redact(About)); !Added) {
        return std::unexpected(Added.error());
    }
    Included.push_back("about.txt");

    for (const std::filesystem::path& Log : LogFiles(In.LogsDir)) {
        const std::string Name = "logs/" + FsNoThrow::ToUtf8(Log.filename());
        if (Result<void> Added = Zip.Add(Name, Redactor.Redact(Tail(ReadAll(Log), MaxLogBytes))); !Added) {
            return std::unexpected(Added.error());
        }
        Included.push_back(Name);
    }
    for (const std::filesystem::path& Report : CrashReports(In.LogsDir)) {
        const std::string Name = "crashes/" + FsNoThrow::ToUtf8(Report.filename());
        if (Result<void> Added = Zip.Add(Name, Redactor.Redact(ReadAll(Report))); !Added) {
            return std::unexpected(Added.error());
        }
        Included.push_back(Name);
    }

    std::string Readme = "Unrecorded diagnostic bundle (" + Stamp + ")\n\n"
                         "This archive was made on your computer when you pressed \"Save diagnostic bundle\". Nothing was uploaded:\n"
                         "attach it to a bug report yourself if you want to.\n\n"
                         "Every file was redacted again on the way out: cookies, tokens, Authorization and visitor headers, e-mail\n"
                         "addresses, your account name and handle, and folders under your user profile (shown as %USERPROFILE%).\n"
                         "Not included: settings.json itself (a summary is in about.txt), cookies, caches, your library and history,\n"
                         "and any memory dump (Unrecorded never writes one).\n\nFiles:\n";
    for (const std::string& Name : Included) {
        Readme += "  " + Name + "\n";
    }
    if (Result<void> Added = Zip.Add("README.txt", Readme); !Added) {
        return std::unexpected(Added.error());
    }
    Result<std::string> Archive = Zip.Finish();
    if (!Archive) {
        return std::unexpected(Archive.error());
    }
    const std::filesystem::path Target = In.OutputFolder / ("unrecorded-diagnostics-" + Stamp + ".zip");
    const auto* Bytes = reinterpret_cast<const std::uint8_t*>(Archive->data());
    if (Result<void> Written = WriteFileAtomic(Target, std::span<const std::uint8_t>(Bytes, Archive->size())); !Written) {
        return std::unexpected(Written.error());
    }
    YTM_LOG(LogCore, Info, "Diagnostic bundle written: {} file(s), {} bytes", Included.size() + 1, Archive->size());
    return Target;
}

} // namespace unsignedhx
