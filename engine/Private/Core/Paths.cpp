#include "engine/Public/Core/Paths.h"

#include <cstdlib>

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
} // namespace

Result<void> Paths::Initialise() {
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
        DataDir = GetKnownFolder(FOLDERID_RoamingAppData) / "ytm-desktop";
        LocalDir = GetKnownFolder(FOLDERID_LocalAppData) / "ytm-desktop";
#else
        // TODO: XDG_CONFIG_HOME / XDG_CACHE_HOME (Linux) and ~/Library (macOS) for the post-Windows ports.
        return MakeError(ErrorCode::InvalidState, "Paths: platform not supported yet");
#endif
    }

    if (DataDir.empty() || LocalDir.empty()) {
        return MakeError(ErrorCode::IoError, "Paths: could not resolve the user profile folders");
    }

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
