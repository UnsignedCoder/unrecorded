#include "engine/Private/Core/PathsPlatform.h"

#include <cstdlib>

// POSIX half of Paths (ADR-0251). Android injects its roots through Paths::InitialiseRoots, so
// there is nothing to look up here; YTM_DESKTOP_HOME still works for host test runs.

namespace unsignedhx::PathsPlatform {

std::filesystem::path ReadHomeOverride() {
    const char* Value = std::getenv("YTM_DESKTOP_HOME");
    return Value && *Value ? std::filesystem::path(Value) : std::filesystem::path();
}

Result<void> ValidateHomeOverride(const std::filesystem::path& Override) {
    if (!Override.is_absolute()) {
        return MakeError(ErrorCode::InvalidArgument, "YTM_DESKTOP_HOME must be an absolute path");
    }
    return {};
}

Result<DefaultBases> ResolveDefaultBases() {
    // TODO: XDG_CONFIG_HOME / XDG_CACHE_HOME (Linux) and ~/Library (macOS) for a desktop POSIX port.
    return MakeError(ErrorCode::InvalidState, "Paths: no default folders on this platform; call Paths::InitialiseRoots first");
}

} // namespace unsignedhx::PathsPlatform
