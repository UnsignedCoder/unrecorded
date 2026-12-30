// Windows half of DiagnosticBundle::OperatingSystem (ADR-0251).

#include "engine/Public/Diagnostics/DiagnosticBundle.h"

#include <format>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace unsignedhx {

std::string DiagnosticBundle::OperatingSystem() {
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
}

} // namespace unsignedhx
