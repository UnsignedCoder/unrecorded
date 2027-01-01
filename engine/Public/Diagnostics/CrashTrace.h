#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /**
     * @brief Reads the traces Android keeps for a process that died (ROADMAP 14.2.5, ADR-0322):
     *        `ApplicationExitInfo.getTraceInputStream()` is a protobuf tombstone for a native
     *        crash (API 31+) and the text "traces" dump for an ANR.
     *
     * Only what a bug report needs is kept, so the report holds no secrets:
     * - tombstone: the signal (number, name, code, fault address), the abort message (redacted
     *   with Logger::Redact, at most MaxAbortMessage bytes), the "cause" lines, and the crashing
     *   thread's name and backtrace: relative pc, the library's file name without its folder
     *   (`base.apk!libytm_engine.so` → `libytm_engine.so`), function and offset, and the GNU
     *   build id that matches the unstripped `.so` kept for symbolication (BUILD.md). Not kept:
     *   registers, memory dumps and tags, other threads, the memory map, open files, the log
     *   buffers and the command line.
     * - ANR: the `"main"` thread's block only (other threads can name files and peers), at most
     *   MaxAnrBytes.
     *
     * The protobuf reader is a bounded wire-format walk (no protobuf library): it reads only the
     * fields above and skips everything else; malformed input is an error, never a crash
     * (CrashTraceTests, with mutated inputs). The field numbers are AOSP's
     * `system/core/debuggerd/proto/tombstone.proto`.
     *
     * @note Pure, thread-safe, no I/O.
     */
    namespace CrashTrace {
        /** One frame of the crashing thread. */
        struct Frame {
            std::uint64_t RelPc = 0;
            std::uint64_t Pc = 0;
            std::string FunctionName;
            std::uint64_t FunctionOffset = 0;
            /** The library's file name, without folders or the APK prefix. */
            std::string FileName;
            /** GNU build id, hex. */
            std::string BuildId;
        };

        /** What a tombstone says about the crash. */
        struct Tombstone {
            std::int32_t Pid = 0;
            std::int32_t Tid = 0;
            std::int32_t SignalNumber = 0;
            std::string SignalName;
            std::int32_t SignalCode = 0;
            std::string SignalCodeName;
            bool bHasFaultAddress = false;
            std::uint64_t FaultAddress = 0;
            /** Redacted and capped. */
            std::string AbortMessage;
            /** The "Cause:" lines (e.g. "null pointer dereference"). */
            std::vector<std::string> Causes;
            std::string ThreadName;
            std::vector<Frame> Frames;
        };

        /** Longest tombstone read. */
        inline constexpr std::size_t MaxTombstoneBytes = 16 * 1024 * 1024;
        /** Most frames kept. */
        inline constexpr std::size_t MaxFrames = 64;
        /** Longest abort message kept. */
        inline constexpr std::size_t MaxAbortMessage = 1024;
        /** Longest ANR main-thread block kept. */
        inline constexpr std::size_t MaxAnrBytes = 32 * 1024;

        /**
         * @brief Parses a protobuf tombstone.
         * @return The crash, or InvalidArgument for anything that isn't a well-formed tombstone.
         */
        Result<Tombstone> ParseTombstone(std::span<const std::uint8_t> Bytes);

        /**
         * @brief The tombstone as text, in the shape of logcat's crash dump so ndk-stack and
         *        llvm-symbolizer users recognise it:
         *        `#00 pc 000000000001a2b4  libytm_engine.so (Fn+20) (BuildId: 1a2b...)`.
         */
        std::string Format(const Tombstone& Crash);

        /** @brief The `"main"` thread's block of an ANR trace, capped; empty if there is none. */
        std::string AnrMainThread(std::string_view Trace);

        /** The trace kinds AndroidHost / Diagnostics.kt pass (HostExitReason::Kind values). */
        enum class TraceKind : int { NativeCrash = 2, Anr = 3 };

        /**
         * @brief A report body for a trace: Format(ParseTombstone()) for a native crash,
         *        AnrMainThread() for an ANR, or one line saying why there is nothing.
         */
        std::string Summarise(int Kind, std::span<const std::uint8_t> Bytes);
    } // namespace CrashTrace

} // namespace unsignedhx
