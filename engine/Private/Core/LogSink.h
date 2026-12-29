#pragma once
#include <string_view>

#include "engine/Public/Core/Logger.h"

namespace unsignedhx::LogSink {
    // Where Logger sends a line besides its file, per platform (ADR-0251):
    // Private/Platform/Win/LogSink.cpp (coloured console + debugger), Private/Platform/Posix/LogSink.cpp
    // (stdout), Private/Platform/Android/LogSink.cpp (logcat). Lines arrive already redacted
    // (Logger::Sanitise); a sink never adds data of its own.

    /**
     * @brief Writes one formatted line to the platform's console (only while console output is on).
     * @param Level The line's level (colour on Windows, priority and the release filter on Android).
     * @param Line The complete line, ending in a newline.
     */
    void WriteToConsole(LogLevel Level, std::string_view Line);

    /**
     * @brief Notes, without allocating, that Logger dropped a message after an internal error.
     *
     * Must not throw: it runs inside Logger::Log's catch block.
     */
    void ReportDroppedMessage() noexcept;
} // namespace unsignedhx::LogSink
