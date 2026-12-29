#include "engine/Private/Core/LogSink.h"

#include <android/log.h>

#include <string>

// Android sink (ADR-0251, ANDROID_PORTABILITY.md "Core/Logger"): logcat with the tag "Unrecorded".
// Any app holding READ_LOGS on a rooted or debug device, and `adb logcat`, can read logcat, so
// release builds send only Warning and above; lines are already redacted by Logger::Sanitise.

namespace unsignedhx::LogSink {

namespace {
    /** The logcat priority for a level. */
    int PriorityOf(const LogLevel Level) {
        switch (Level) {
            case LogLevel::Trace:    return ANDROID_LOG_VERBOSE;
            case LogLevel::Debug:    return ANDROID_LOG_DEBUG;
            case LogLevel::Info:     return ANDROID_LOG_INFO;
            case LogLevel::Warning:  return ANDROID_LOG_WARN;
            case LogLevel::Error:    return ANDROID_LOG_ERROR;
            case LogLevel::Critical: return ANDROID_LOG_FATAL;
        }
        return ANDROID_LOG_INFO;
    }
} // namespace

void WriteToConsole(const LogLevel Level, const std::string_view Line) {
#ifdef NDEBUG
    if (Level < LogLevel::Warning) {
        return;
    }
#endif
    // logcat adds its own newline and timestamp.
    std::string Text(Line);
    if (!Text.empty() && Text.back() == '\n') {
        Text.pop_back();
    }
    __android_log_write(PriorityOf(Level), "Unrecorded", Text.c_str());
}

void ReportDroppedMessage() noexcept { __android_log_write(ANDROID_LOG_WARN, "Unrecorded", "Logger: dropped a message after an internal error"); }

} // namespace unsignedhx::LogSink
