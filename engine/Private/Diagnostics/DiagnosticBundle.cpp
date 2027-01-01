#include "engine/Public/Diagnostics/DiagnosticBundle.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <span>
#include <sstream>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LocalTime.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Diagnostics/ZipWriter.h"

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

    /** crash-*.txt from each folder, newest first (the names sort by time). */
    std::vector<std::filesystem::path> CrashReports(const std::filesystem::path& Dir, const std::filesystem::path& Extra) {
        std::vector<std::filesystem::path> Out;
        std::error_code Ec;
        for (const std::filesystem::path* Folder : {&Dir, &Extra}) {
            if (Folder->empty() || (Folder == &Extra && Extra == Dir)) {
                continue;
            }
            FsNoThrow::ForEachEntry(*Folder, [&](const std::filesystem::directory_entry& Entry) {
                const std::string Name = FsNoThrow::ToUtf8(Entry.path().filename());
                if (Entry.is_regular_file(Ec) && Name.starts_with("crash-") && Name.ends_with(".txt")) {
                    Out.push_back(Entry.path());
                }
            });
        }
        std::ranges::sort(Out, [](const std::filesystem::path& A, const std::filesystem::path& B) { return A.filename() > B.filename(); });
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

Result<std::filesystem::path> DiagnosticBundle::Write(const Request& In) {
    std::error_code Ec;
    if (In.OutputFolder.empty() || !std::filesystem::is_directory(In.OutputFolder, Ec)) {
        return MakeError(ErrorCode::InvalidArgument, "the chosen folder doesn't exist");
    }
    // Local wall-clock time through the LocalTime seam (no localtime_s / localtime_r here).
    const auto LocalNow = std::chrono::floor<std::chrono::seconds>(In.Now) + std::chrono::minutes{LocalTime::UtcOffsetMinutes(In.Now)};
    const auto LocalDay = std::chrono::floor<std::chrono::days>(LocalNow);
    const std::chrono::year_month_day Date{LocalDay};
    const std::chrono::hh_mm_ss Clock{LocalNow - LocalDay};
    const int Year = static_cast<int>(Date.year());
    const auto Month = static_cast<int>(static_cast<unsigned>(Date.month()));
    const auto Day = static_cast<int>(static_cast<unsigned>(Date.day()));
    const auto Hour = static_cast<int>(Clock.hours().count());
    const auto Minute = static_cast<int>(Clock.minutes().count());
    const auto Second = static_cast<int>(Clock.seconds().count());
    const auto DosTime = static_cast<std::uint16_t>((Hour << 11) | (Minute << 5) | (Second / 2));
    const auto DosDate = static_cast<std::uint16_t>(((std::max(Year, 1980) - 1980) << 9) | (Month << 5) | Day);
    const std::string Stamp = std::format("{:04}{:02}{:02}-{:02}{:02}{:02}", Year, Month, Day, Hour, Minute, Second);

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
    for (const std::filesystem::path& Report : CrashReports(In.LogsDir, In.CrashDir)) {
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
                         "addresses, your account name and handle, and folders under your user profile (shown as %USERPROFILE%, or <app-data> and <shared-storage>\n"
                         "on Android).\n"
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
