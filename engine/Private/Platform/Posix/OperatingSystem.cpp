// POSIX half of DiagnosticBundle::OperatingSystem (ADR-0251): the kernel's name and release.
// Android replaces it (Private/Platform/Android/OperatingSystem.cpp).

#include "engine/Public/Diagnostics/DiagnosticBundle.h"

#include <format>

#include <sys/utsname.h>

namespace unsignedhx {

std::string DiagnosticBundle::OperatingSystem() {
    utsname Name{};
    if (uname(&Name) != 0) {
        return "POSIX (version unknown)";
    }
    return std::format("{} {} ({})", Name.sysname, Name.release, Name.machine);
}

} // namespace unsignedhx
