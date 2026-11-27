#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace unsignedhx {

    /**
     * @brief Writes a symbolized stack trace to `crash-<time>.txt` when the process crashes
     *        (plan 9.9).
     *
     * Only the exception code, address and the faulting thread's call stack (module, function,
     * file name and line) are written. Deliberately no minidump, not even an opt-in one
     * (ADR-0054): process memory, and the stack itself, can hold session cookies, and this
     * file is meant to be shared when reporting a bug. Nothing is uploaded.
     *
     * Covered: unhandled SEH exceptions (access violations; stack overflows on the installing
     * thread, thanks to a 64 KB stack guarantee), plus C runtime failures turned into our own
     * codes: abort() and std::terminate (AbortCode), pure virtual calls (PureCallCode) and
     * invalid CRT parameters (InvalidParameterCode). Not covered: `__fastfail` (the kernel
     * ends the process without running any handler) and crashes inside the handler itself.
     *
     * @note Install once, early in main(). The handler runs on the crashing thread with the
     *       process in an unknown state, so it allocates little and writes with plain Win32
     *       file calls, not the Logger (which takes locks). Windows Error Reporting still sees
     *       the crash afterwards.
     * @see docs/PLATFORM_WINDOWS.md (Crash handling), CrashReporterTests (crashes a child process)
     */
    namespace CrashReporter {
        /** Exception code for abort() and std::terminate(). */
        inline constexpr unsigned long AbortCode = 0xE0A60001ul;
        /** Exception code for a pure virtual function call. */
        inline constexpr unsigned long PureCallCode = 0xE0A60002ul;
        /** Exception code for an invalid parameter passed to the C runtime. */
        inline constexpr unsigned long InvalidParameterCode = 0xE0A60003ul;

        /**
         * @brief Installs the unhandled-exception filter and the C runtime failure hooks.
         * @param Directory Folder for crash reports (the logs folder). Created if missing.
         */
        void Install(const std::filesystem::path& Directory);

        /**
         * @brief The first lines of a report: app version, code, what the code means, address.
         *        Used by the handler and by tests (no real crash needed).
         * @param Code SEH exception code (or one of ours).
         * @param Address Faulting instruction.
         */
        std::string FormatHeader(unsigned long Code, const void* Address);

        /** @brief Plain-words meaning of an exception code ("access violation", ...). */
        std::string_view DescribeCode(unsigned long Code);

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

        /**
         * @brief Frees the symbol tables CaptureThreadStack loaded (tens of MB for Qt and the GPU
         *        driver). Call when a report is finished; the next capture loads them again.
         */
        void ReleaseSymbols();
    } // namespace CrashReporter

} // namespace unsignedhx
