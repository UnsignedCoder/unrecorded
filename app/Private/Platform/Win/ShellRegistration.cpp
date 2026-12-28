#include "app/Public/Platform/Win/ShellRegistration.h"

#include <windows.h>
#include <shlobj.h>

#include "app/Public/Platform/LaunchArguments.h"

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace unsignedhx {

namespace {
    /** Sets a REG_SZ value, creating the key. Empty ValueName = the key's default value. */
    Result<void> SetString(const std::wstring& SubKey, const wchar_t* ValueName, const std::wstring& Value) {
        HKEY Key = nullptr;
        LSTATUS Status = RegCreateKeyExW(HKEY_CURRENT_USER, SubKey.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &Key, nullptr);
        if (Status != ERROR_SUCCESS) {
            return MakeError(ErrorCode::IoError, "RegCreateKeyEx failed: " + std::to_string(Status));
        }
        const auto Bytes = static_cast<DWORD>((Value.size() + 1) * sizeof(wchar_t));
        Status = RegSetValueExW(Key, ValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(Value.c_str()), Bytes);
        RegCloseKey(Key);
        if (Status != ERROR_SUCCESS) {
            return MakeError(ErrorCode::IoError, "RegSetValueEx failed: " + std::to_string(Status));
        }
        return {};
    }

    /**
     * Reads a REG_SZ value; anything else, REG_EXPAND_SZ included, counts as absent. Without
     * RRF_NOEXPAND, RRF_RT_REG_SZ also accepts a REG_EXPAND_SZ value and returns it expanded, so
     * a command with %VARIABLES% would have read as ours (ADR-0238).
     */
    std::optional<std::wstring> GetString(const std::wstring& SubKey, const wchar_t* ValueName) {
        DWORD Type = 0;
        DWORD Bytes = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, SubKey.c_str(), ValueName, RRF_RT_REG_SZ | RRF_NOEXPAND, &Type, nullptr, &Bytes) != ERROR_SUCCESS || Bytes == 0) {
            return std::nullopt;
        }
        std::wstring Out(Bytes / sizeof(wchar_t), L'\0');
        if (RegGetValueW(HKEY_CURRENT_USER, SubKey.c_str(), ValueName, RRF_RT_REG_SZ | RRF_NOEXPAND, &Type, Out.data(), &Bytes) != ERROR_SUCCESS) {
            return std::nullopt;
        }
        Out.resize(wcsnlen(Out.c_str(), Out.size()));
        return Out;
    }

    std::wstring ToWide(const QString& Text) { return Text.toStdWString(); }
} // namespace

ShellRegistration::ShellRegistration(std::wstring InClassesRoot, std::wstring InRunKey) : ClassesRoot(std::move(InClassesRoot)), RunKey(std::move(InRunKey)) {}

std::wstring ShellRegistration::CurrentExePath() {
    std::wstring Path(MAX_PATH * 4, L'\0');
    Path.resize(GetModuleFileNameW(nullptr, Path.data(), static_cast<DWORD>(Path.size())));
    return Path;
}

Result<void> ShellRegistration::RegisterProtocol(const std::wstring& ExePath) const {
    if (ExePath.empty() || ExePath.find(L'"') != std::wstring::npos) {
        return MakeError(ErrorCode::InvalidArgument, "bad executable path");
    }
    const std::wstring Root = ClassesRoot + L"\\" + ProtocolName;
    const std::wstring Command = ToWide(LaunchArguments::ProtocolCommand(QString::fromStdWString(ExePath)));
    Result<void> Step = SetString(Root, nullptr, L"URL:Unrecorded link");
    if (Step) {
        Step = SetString(Root, L"URL Protocol", L"");
    }
    if (Step) {
        Step = SetString(Root + L"\\DefaultIcon", nullptr, L"\"" + ExePath + L"\",0");
    }
    if (Step) {
        Step = SetString(Root + L"\\shell\\open\\command", nullptr, Command);
    }
    if (!Step) {
        (void)UnregisterProtocol(); // never leave half a handler behind
        return Step;
    }
    if (ClassesRoot == DefaultClassesRoot) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    return {};
}

Result<void> ShellRegistration::UnregisterProtocol() const {
    const std::wstring Root = ClassesRoot + L"\\" + ProtocolName;
    const LSTATUS Status = RegDeleteTreeW(HKEY_CURRENT_USER, Root.c_str());
    if (Status != ERROR_SUCCESS && Status != ERROR_FILE_NOT_FOUND) {
        return MakeError(ErrorCode::IoError, "RegDeleteTree failed: " + std::to_string(Status));
    }
    // RegDeleteTree leaves the (now empty) key itself on some versions.
    (void)RegDeleteKeyW(HKEY_CURRENT_USER, Root.c_str());
    if (ClassesRoot == DefaultClassesRoot) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    return {};
}

std::optional<std::wstring> ShellRegistration::GetProtocolCommand() const {
    return GetString(ClassesRoot + L"\\" + ProtocolName + L"\\shell\\open\\command", nullptr);
}

Result<void> ShellRegistration::EnableAutostart(const std::wstring& ExePath) const {
    if (ExePath.empty() || ExePath.find(L'"') != std::wstring::npos) {
        return MakeError(ErrorCode::InvalidArgument, "bad executable path");
    }
    return SetString(RunKey, RunValueName, ToWide(LaunchArguments::AutostartCommand(QString::fromStdWString(ExePath))));
}

Result<void> ShellRegistration::DisableAutostart() const {
    HKEY Key = nullptr;
    LSTATUS Status = RegOpenKeyExW(HKEY_CURRENT_USER, RunKey.c_str(), 0, KEY_SET_VALUE, &Key);
    if (Status == ERROR_FILE_NOT_FOUND) {
        return {};
    }
    if (Status != ERROR_SUCCESS) {
        return MakeError(ErrorCode::IoError, "RegOpenKeyEx failed: " + std::to_string(Status));
    }
    Status = RegDeleteValueW(Key, RunValueName);
    RegCloseKey(Key);
    if (Status != ERROR_SUCCESS && Status != ERROR_FILE_NOT_FOUND) {
        return MakeError(ErrorCode::IoError, "RegDeleteValue failed: " + std::to_string(Status));
    }
    return {};
}

std::optional<std::wstring> ShellRegistration::GetAutostartCommand() const { return GetString(RunKey, RunValueName); }

} // namespace unsignedhx
