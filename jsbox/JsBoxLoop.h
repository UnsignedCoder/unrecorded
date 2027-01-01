#pragma once
// The JS sandbox's request loop (ADR-0010, ADR-0255), shared by the desktop's ytm-jsbox.exe (stdin
// and stdout) and Android's libytm_jsbox.so (one end of a socketpair). One copy of the protocol:
//   {"id":1,"op":"load","source":"..."}                 -> {"id":1,"ok":true}
//   {"id":2,"op":"call","fn":"name","args":["a","b"]}   -> {"id":2,"ok":true,"result":"..."}
//   {"id":3,"op":"reset"}                               -> {"id":3,"ok":true}
//   {"id":4,"op":"inspect"}                             -> {"id":4,"ok":true,"result":{...}} (only with Describe)
//   errors                                              -> {"id":N,"ok":false,"error":"..."}

#include <chrono>
#include <cstddef>
#include <functional>

#include <nlohmann/json.hpp>

namespace unsignedhx::jsbox {

    /** @brief Limits and hooks for one box. The defaults are the desktop's (ADR-0010b). */
    struct LoopOptions {
        /** QuickJS heap cap. Measured 2026-11-26: preprocessing a 2.7 MB base.js peaks at 176 MB (meriyah AST). */
        std::size_t MemoryLimitBytes = 384ull * 1024 * 1024;
        /** QuickJS stack cap; must stay well under the native stack of the thread running the loop. */
        std::size_t MaxStackBytes = 16ull * 1024 * 1024;
        /** The largest request line accepted; longer ones are drained and answered with an error. */
        std::size_t MaxLineBytes = 8ull * 1024 * 1024;
        /**
         * Watchdog: the process `_exit`s when one operation runs this long past its own deadline
         * (QuickJS's interrupt handler can't reach a wedge in native code). Zero = no watchdog.
         */
        std::chrono::milliseconds WatchdogGrace{0};
        /** Answers `{"op":"inspect"}` with a JSON object; empty = the op is unknown (desktop). */
        std::function<nlohmann::json()> Describe;
        /** Accepts the test-only `{"op":"stall","ms":N}` (a wedge the interrupt can't stop). Debug builds only. */
        bool bTestOps = false;
    };

    /** Exit code when the watchdog ends the process. */
    constexpr int WatchdogExitCode = 70;

    /**
     * @brief Serves requests read from InFd and writes replies to OutFd until InFd ends.
     * @return 0 at end of input, 1 when QuickJS couldn't start or a reply couldn't be written.
     */
    int RunJsBoxLoop(int InFd, int OutFd, const LoopOptions& Options);

    /** @brief The same over one bidirectional descriptor (Android's socket, ADR-0255). */
    int RunJsBoxLoop(int Fd, const LoopOptions& Options = {});

} // namespace unsignedhx::jsbox
