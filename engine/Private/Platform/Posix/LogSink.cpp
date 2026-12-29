#include "engine/Private/Core/LogSink.h"

#include <unistd.h>

#include <cstdio>

// Plain POSIX console sink (ADR-0251): stdout, no colours. Android uses Platform/Android/LogSink.cpp.

namespace unsignedhx::LogSink {

void WriteToConsole(const LogLevel Level, const std::string_view Line) {
    (void)Level;
    std::fwrite(Line.data(), 1, Line.size(), stdout);
    std::fflush(stdout);
}

void ReportDroppedMessage() noexcept {
    static constexpr char Message[] = "[ytm] Logger: dropped a message after an internal error\n";
    // write(2) is async-signal-safe and allocates nothing.
    const ssize_t Ignored = ::write(STDERR_FILENO, Message, sizeof(Message) - 1);
    (void)Ignored;
}

} // namespace unsignedhx::LogSink
