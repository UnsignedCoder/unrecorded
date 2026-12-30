#include "engine/Public/Core/LocalTime.h"

// Windows half of LocalTime (ADR-0251): the C++20 time zone database (ICU in the OS).

namespace unsignedhx::LocalTime {

int UtcOffsetMinutes(const std::chrono::system_clock::time_point At) {
    return static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(std::chrono::current_zone()->get_info(At).offset).count());
}

} // namespace unsignedhx::LocalTime
