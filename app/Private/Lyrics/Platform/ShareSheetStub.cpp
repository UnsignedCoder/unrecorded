#include "app/Public/Lyrics/ShareSheet.h"

namespace unsignedhx {

bool ShowShareSheet(std::uintptr_t, SharePayload, std::string& OutError) {
    OutError = "Sharing isn't available on this system";
    return false;
}

} // namespace unsignedhx
