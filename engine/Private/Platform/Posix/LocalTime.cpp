#include "engine/Public/Core/LocalTime.h"

#include <ctime>

// POSIX half of LocalTime (ADR-0251): localtime_r fills tm_gmtoff (bionic and glibc). The
// NDK's libc++ has no std::chrono::current_zone.

namespace unsignedhx::LocalTime {

int UtcOffsetMinutes(const std::chrono::system_clock::time_point At) {
    const std::time_t T = std::chrono::system_clock::to_time_t(At);
    std::tm Local{};
    if (localtime_r(&T, &Local) == nullptr) {
        return 0;
    }
    return static_cast<int>(Local.tm_gmtoff / 60);
}

} // namespace unsignedhx::LocalTime
