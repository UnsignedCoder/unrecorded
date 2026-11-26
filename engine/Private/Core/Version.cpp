#include "engine/Public/Core/Version.h"

// Regenerated on every build by cmake/GitRevision.cmake, rewritten only when the SHA changes.
#include "engine/Private/Core/GitRevision.h"

namespace unsignedhx {
#if YTM_RELEASE_BUILD
    const char* const BuildVersion = YTM_PROJECT_VERSION;
#else
    const char* const BuildVersion = YTM_PROJECT_VERSION "-dev+" YTM_GIT_REVISION;
#endif
    const char* const GitRevision = YTM_GIT_REVISION;
} // namespace unsignedhx
