#include "engine/Private/Core/PathsPlatform.h"

#include <cstdlib>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

// Windows half of Paths (ADR-0251): known folders, the environment and the drive type.

namespace unsignedhx::PathsPlatform {

namespace {
    /** A known folder's path (created if missing), or empty. */
    std::filesystem::path GetKnownFolder(const KNOWNFOLDERID& FolderId) {
        PWSTR RawPath = nullptr;
        std::filesystem::path Result;
        if (SUCCEEDED(SHGetKnownFolderPath(FolderId, KF_FLAG_CREATE, nullptr, &RawPath))) {
            Result = RawPath;
        }
        CoTaskMemFree(RawPath);
        return Result;
    }
} // namespace

std::filesystem::path ReadHomeOverride() {
    // _wdupenv_s: the wide environment (any character) without MSVC's getenv deprecation warning.
    wchar_t* Value = nullptr;
    size_t Length = 0;
    if (_wdupenv_s(&Value, &Length, L"YTM_DESKTOP_HOME") != 0 || !Value) {
        return {};
    }
    std::filesystem::path Result(Value);
    free(Value);
    return Result;
}

Result<void> ValidateHomeOverride(const std::filesystem::path& Override) {
    // The override decides where settings, logs and (later) credentials live, so it must
    // be a local absolute path. A UNC path (\\server\share, \\?\UNC\...) would send them
    // off the machine and leak the user's NTLM hash on connect (M0 security pass).
    const std::wstring Raw = Override.wstring();
    const bool bUnc = Raw.starts_with(L"\\\\") || Raw.starts_with(L"//");
    if (bUnc || !Override.is_absolute() || !Override.has_root_name()) {
        return MakeError(ErrorCode::InvalidArgument, "YTM_DESKTOP_HOME must be a local absolute path like C:\\dir (UNC/network/relative paths are rejected)");
    }
    const std::wstring Root = Override.root_name().wstring() + L"\\";
    if (GetDriveTypeW(Root.c_str()) == DRIVE_REMOTE) {
        return MakeError(ErrorCode::InvalidArgument, "YTM_DESKTOP_HOME points at a network drive; use a local disk");
    }
    return {};
}

Result<DefaultBases> ResolveDefaultBases() {
    DefaultBases Bases{.Roaming = GetKnownFolder(FOLDERID_RoamingAppData), .Local = GetKnownFolder(FOLDERID_LocalAppData)};
    if (Bases.Roaming.empty() || Bases.Local.empty()) {
        return MakeError(ErrorCode::IoError, "Paths: could not resolve the user profile folders");
    }
    return Bases;
}

} // namespace unsignedhx::PathsPlatform
