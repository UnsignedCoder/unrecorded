#include "engine/Public/Core/Paths.h"

#include <cstdlib>

#include "engine/Public/Core/SafeFs.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace unsignedhx {

std::filesystem::path Paths::DataDir;
std::filesystem::path Paths::LocalDir;
std::vector<std::string> Paths::MigrationReport;

namespace {
    /** Reads an environment variable without tripping MSVC's getenv deprecation warning. */
    std::filesystem::path ReadEnvPath(const wchar_t* Name) {
#ifdef _WIN32
        wchar_t* Value = nullptr;
        size_t Length = 0;
        if (_wdupenv_s(&Value, &Length, Name) != 0 || !Value) {
            return {};
        }
        std::filesystem::path Result(Value);
        free(Value);
        return Result;
#else
        (void)Name;
        return {};
#endif
    }

#ifdef _WIN32
    std::filesystem::path GetKnownFolder(const KNOWNFOLDERID& FolderId) {
        PWSTR RawPath = nullptr;
        std::filesystem::path Result;
        if (SUCCEEDED(SHGetKnownFolderPath(FolderId, KF_FLAG_CREATE, nullptr, &RawPath))) {
            Result = RawPath;
        }
        CoTaskMemFree(RawPath);
        return Result;
    }
#endif

    /** UTF-8 text of a path for log lines (std::filesystem::path::string() throws on unmappable characters). */
    std::string ToUtf8(const std::filesystem::path& Path) {
        const std::u8string Text = Path.u8string();
        return std::string(Text.begin(), Text.end());
    }

    /** True if Path is a junction, symlink or other reparse point (never followed for a move). */
    bool IsReparsePoint(const std::filesystem::path& Path) {
#ifdef _WIN32
        const DWORD Attributes = GetFileAttributesW(Path.c_str());
        return Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
        std::error_code Ec;
        return std::filesystem::is_symlink(std::filesystem::symlink_status(Path, Ec));
#endif
    }
} // namespace

Paths::Migration Paths::MigrateLegacyFolder(const std::filesystem::path& Legacy, const std::filesystem::path& Current, std::string& OutDetail) {
    std::error_code Ec;
    OutDetail.clear();
    if (!std::filesystem::exists(std::filesystem::symlink_status(Legacy, Ec))) {
        return Migration::NothingToMigrate;
    }
    // A planted junction at the old name would otherwise become our data folder, pointing anywhere.
    if (IsReparsePoint(Legacy)) {
        OutDetail = "Not migrating " + ToUtf8(Legacy) + ": it is a junction or symlink; using " + ToUtf8(Current);
        return Migration::SkippedReparsePoint;
    }
    if (!std::filesystem::is_directory(Legacy, Ec)) {
        return Migration::NothingToMigrate; // a stray file with the old name is not our data
    }

    if (std::filesystem::exists(std::filesystem::symlink_status(Current, Ec))) {
        const bool bEmptyDirectory = !IsReparsePoint(Current) && std::filesystem::is_directory(Current, Ec) && std::filesystem::is_empty(Current, Ec) && !Ec;
        if (!bEmptyDirectory) {
            // Both hold data: merging could mix two accounts' caches and keys. Keep the new one.
            OutDetail = "Both " + ToUtf8(Legacy) + " and " + ToUtf8(Current) + " exist: not merging, using the new folder; the old one is left untouched";
            return Migration::KeptCurrent;
        }
        std::filesystem::remove(Current, Ec);
        if (Ec) {
            OutDetail = "Couldn't replace the empty " + ToUtf8(Current) + " (" + Ec.message() + "): using " + ToUtf8(Legacy) + " this run";
            return Migration::UsingLegacy;
        }
    }

#ifdef _WIN32
    // A rename by handle (never a copy): atomic on one volume; across volumes (folder redirection)
    // or with files in use it fails, and nothing is half-moved. The folder is opened with
    // FILE_FLAG_OPEN_REPARSE_POINT and checked through that handle, so a junction swapped in after
    // the check above is refused too (SafeFs, M0-10).
    if (Result<void> Moved = SafeFs::Rename(Legacy, Current, false); !Moved) {
        if (Moved.error().Code == ErrorCode::InvalidState && SafeFs::IsReparsePoint(Legacy)) {
            OutDetail = "Not migrating " + ToUtf8(Legacy) + ": it is a junction or symlink; using " + ToUtf8(Current);
            return Migration::SkippedReparsePoint;
        }
        OutDetail = "Couldn't move " + ToUtf8(Legacy) + " to " + ToUtf8(Current) + " (" + Moved.error().Message + "): using the old folder this run, retrying next start";
        return Migration::UsingLegacy;
    }
#else
    std::filesystem::rename(Legacy, Current, Ec);
    if (Ec) {
        OutDetail = "Couldn't move " + ToUtf8(Legacy) + " to " + ToUtf8(Current) + " (" + Ec.message() + "): using the old folder this run";
        return Migration::UsingLegacy;
    }
#endif
    OutDetail = "Moved " + ToUtf8(Legacy) + " to " + ToUtf8(Current);
    return Migration::Moved;
}

const std::vector<std::string>& Paths::GetMigrationReport() { return MigrationReport; }

Result<void> Paths::Initialise() {
    MigrationReport.clear();
    if (const std::filesystem::path Override = ReadEnvPath(L"YTM_DESKTOP_HOME"); !Override.empty()) {
        // The override decides where settings, logs and (later) credentials live, so it must
        // be a local absolute path. A UNC path (\\server\share, \\?\UNC\...) would send them
        // off the machine and leak the user's NTLM hash on connect (M0 security pass).
        const std::wstring Raw = Override.wstring();
        const bool bUnc = Raw.starts_with(L"\\\\") || Raw.starts_with(L"//");
        if (bUnc || !Override.is_absolute() || !Override.has_root_name()) {
            return MakeError(ErrorCode::InvalidArgument, "YTM_DESKTOP_HOME must be a local absolute path like C:\\dir (UNC/network/relative paths are rejected)");
        }
#ifdef _WIN32
        const std::wstring Root = Override.root_name().wstring() + L"\\";
        if (GetDriveTypeW(Root.c_str()) == DRIVE_REMOTE) {
            return MakeError(ErrorCode::InvalidArgument, "YTM_DESKTOP_HOME points at a network drive; use a local disk");
        }
#endif
        DataDir = Override / "roaming";
        LocalDir = Override / "local";
    } else {
#ifdef _WIN32
        const std::filesystem::path Roaming = GetKnownFolder(FOLDERID_RoamingAppData);
        const std::filesystem::path Local = GetKnownFolder(FOLDERID_LocalAppData);
        if (Roaming.empty() || Local.empty()) {
            return MakeError(ErrorCode::IoError, "Paths: could not resolve the user profile folders");
        }
        // The rename to Unrecorded (9.11.4): move each old folder once; never merge.
        const auto Resolve = [](const std::filesystem::path& Base) {
            std::string Detail;
            const Migration Outcome = MigrateLegacyFolder(Base / LegacyFolderName, Base / FolderName, Detail);
            if (!Detail.empty()) {
                MigrationReport.push_back(std::move(Detail));
            }
            return Outcome == Migration::UsingLegacy ? Base / LegacyFolderName : Base / FolderName;
        };
        DataDir = Resolve(Roaming);
        LocalDir = Resolve(Local);
#else
        // TODO: XDG_CONFIG_HOME / XDG_CACHE_HOME (Linux) and ~/Library (macOS) for the post-Windows ports.
        return MakeError(ErrorCode::InvalidState, "Paths: platform not supported yet");
#endif
    }

    if (DataDir.empty() || LocalDir.empty()) {
        return MakeError(ErrorCode::IoError, "Paths: could not resolve the user profile folders");
    }
    // Everything below the two roots must be link-free for SafeFs (M0-10); the roots themselves
    // and their parents are the user's business (AppData may legitimately be redirected).
    SafeFs::AddTrustedRoot(DataDir);
    SafeFs::AddTrustedRoot(LocalDir);

    for (const auto& Dir : {DataDir, LocalDir, GetLogsDir(), GetCacheDir(), GetSkinsDir(), GetThemesDir()}) {
        std::error_code Ec;
        std::filesystem::create_directories(Dir, Ec);
        if (Ec) {
            return MakeError(ErrorCode::IoError, "Paths: cannot create " + Dir.string() + ": " + Ec.message());
        }
    }
    return {};
}

const std::filesystem::path& Paths::GetDataDir() { return DataDir; }
const std::filesystem::path& Paths::GetLocalDir() { return LocalDir; }
std::filesystem::path Paths::GetLogsDir() { return LocalDir / "logs"; }
std::filesystem::path Paths::GetCacheDir() { return LocalDir / "cache"; }
std::filesystem::path Paths::GetSkinsDir() { return DataDir / "skins"; }
std::filesystem::path Paths::GetThemesDir() { return DataDir / "themes"; }
std::filesystem::path Paths::GetSettingsFile() { return DataDir / "settings.json"; }

} // namespace unsignedhx
