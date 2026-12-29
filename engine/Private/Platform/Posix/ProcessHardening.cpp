#include "engine/Public/Core/ProcessHardening.h"

#include "engine/Public/Core/LogCategories.h"

// POSIX and Android half of ProcessHardening (ADR-0251, ROADMAP 14.1.8): there is no DLL search
// order to fix. Android app processes fork from the zygote (LD_PRELOAD and LD_LIBRARY_PATH don't
// reach them) and the APK rules replace the loader checks. The environment is left alone: Qt's
// Android launcher passes its own QT_* settings through it.

namespace unsignedhx {

void* LoadSystemLibrary(const std::string_view FileName) {
    (void)FileName;
    return nullptr;
}

std::string LoadedModulePath(const std::string_view FileName) {
    (void)FileName;
    return {};
}

std::vector<std::string> ClearLoaderEnvironment() { return {}; }

void HardenProcess() {
    YTM_LOG(LogCore, Info, "Process hardening: nothing to apply on this platform (the app sandbox and the packaging rules cover it)");
}

} // namespace unsignedhx
