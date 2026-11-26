#pragma once

#include <filesystem>
#include <string>

namespace unsignedhx {

    /**
     * @brief Writes a symbolized stack trace to `crash-<time>.txt` when the process crashes
     *        (plan 9.9, started early to diagnose a crash reported on 2026-11-26).
     *
     * Only the exception code, address and the faulting thread's call stack (module, function,
     * file:line) are written. Deliberately no minidump: process memory can hold session
     * cookies, and this file is meant to be shared when reporting a bug. Nothing is uploaded.
     *
     * @note Install once, early in main(). The handler runs on the crashing thread with the
     *       process in an unknown state, so it allocates nothing it doesn't have to and writes
     *       with plain Win32 file calls, not the Logger (which takes locks).
     * @see docs/PLATFORM_WINDOWS.md
     */
    namespace CrashReporter {
        /**
         * @brief Installs the unhandled-exception handler.
         * @param Directory Folder for crash reports (the logs folder). Created if missing.
         */
        void Install(const std::filesystem::path& Directory);

        /**
         * @brief Formats the report for an exception at Address with the given frames; used by
         *        the handler and by tests (no real crash needed).
         */
        std::string FormatHeader(unsigned long Code, const void* Address);

        /**
         * @brief Briefly suspends another thread of this process and returns its symbolized call
         *        stack (one frame per line, file names without folders). Used by the UI stall
         *        detector to show what the GUI thread was doing when it froze. While the thread is
         *        suspended only RtlVirtualUnwind and plain stack reads run (no allocation, no
         *        dbghelp), so a lock the thread holds can't deadlock the caller; symbols are
         *        resolved after it resumes.
         * @param ThreadId Win32 id of the thread (GetCurrentThreadId() on that thread).
         * @param MaxFrames Frames to report.
         * @return The stack, or a one-line reason if it couldn't be captured.
         */
        std::string CaptureThreadStack(unsigned long ThreadId, int MaxFrames = 24);
    } // namespace CrashReporter

} // namespace unsignedhx
