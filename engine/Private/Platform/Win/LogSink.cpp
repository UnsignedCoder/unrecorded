#include "engine/Private/Core/LogSink.h"

#include <iostream>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Windows console sink (ADR-0251): coloured stdout plus the debugger's output window.

namespace unsignedhx::LogSink {

void WriteToConsole(const LogLevel Level, const std::string_view Line) {
    const HANDLE ConsoleHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    // Same colour scheme as the original logger, extended to the new levels:
    // 8=DarkGray, 11=Cyan, 10=Green, 6=Yellow, 12=Red, 79=White on Red, 7=LightGray (default)
    WORD Colour = 7;
    switch (Level) {
        case LogLevel::Trace:    Colour = 8;  break;
        case LogLevel::Debug:    Colour = 11; break;
        case LogLevel::Info:     Colour = 10; break;
        case LogLevel::Warning:  Colour = 6;  break;
        case LogLevel::Error:    Colour = 12; break;
        case LogLevel::Critical: Colour = 79; break;
    }
    SetConsoleTextAttribute(ConsoleHandle, Colour);
    std::cout << Line;
    SetConsoleTextAttribute(ConsoleHandle, 7);
    // Visible in the debugger output window even for the windowed (no console) app.
    OutputDebugStringA(std::string(Line).c_str());
}

void ReportDroppedMessage() noexcept { OutputDebugStringA("[ytm] Logger: dropped a message after an internal error\n"); }

} // namespace unsignedhx::LogSink
