#pragma once
#include <chrono>

namespace unsignedhx::LocalTime {
    /**
     * @brief The local time zone's offset from UTC at At, in minutes (east positive, DST
     *        included). Windows: `std::chrono::current_zone()`; POSIX: `localtime_r` and
     *        `tm_gmtoff` (the NDK's libc++ has no time zone database).
     */
    int UtcOffsetMinutes(std::chrono::system_clock::time_point At);

    /** @brief UtcOffsetMinutes for now. */
    inline int UtcOffsetMinutes() { return UtcOffsetMinutes(std::chrono::system_clock::now()); }

    /** @brief At as local wall-clock time, in days since 1970-01-01 (the local calendar day). */
    inline std::chrono::sys_days LocalDay(const std::chrono::system_clock::time_point At) {
        return std::chrono::floor<std::chrono::days>(At + std::chrono::minutes{UtcOffsetMinutes(At)});
    }
} // namespace unsignedhx::LocalTime
