#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class IAndroidHost;

    /**
     * @brief Runs third-party JavaScript (YouTube's cipher/n-param snippets) out of process
     *        (ADR-0010) in a capability-less AppContainer (ADR-0010b), or on Android in the
     *        isolated `JsBoxService` (ADR-0255, ADR-0338).
     *
     * Android: each box is one `:jsbox` process bound through `IAndroidHost::AttachJsBox` with the
     * child end of a socketpair, speaking the same JSON lines. A reply later than the timeout
     * unbinds it and the next call binds a fresh instance (`jsbox_<n+1>`); 60 s without a call
     * unbinds it too (SetIdleTimeout), so the process isn't resident while idle.
     *
     * The desktop child (`ytm-jsbox.exe`) is launched with:
     * - an **AppContainer token with zero capabilities** (implicitly low integrity): no network,
     *   no access to the user's files (cookies.bin) or registry, process mitigations on (ADR-0010b)
     * - a **job object**: 512 MB memory cap, one process (no children), killed with the job
     *   handle, UI restrictions (no clipboard/desktop/global atoms), die on unhandled exception
     * - **only its two pipe handles inherited** (explicit handle list)
     *
     * Inside, QuickJS has no std/os/network APIs, a 384 MB heap cap and per-call deadlines.
     * If a reply doesn't arrive within the host timeout, the job is killed and the next call
     * respawns a fresh child.
     *
     * @note Thread-safe (calls are serialised).
     */
    class JsSandbox {
    public:
        /** @param InExePath Path to ytm-jsbox.exe (installed next to the app). */
        explicit JsSandbox(std::filesystem::path InExePath);
        ~JsSandbox();
        JsSandbox(const JsSandbox&) = delete;
        JsSandbox& operator=(const JsSandbox&) = delete;

        /** @brief Evaluates source in the global scope (defines functions). */
        Result<void> Load(const std::string& Source, std::chrono::milliseconds Timeout = std::chrono::milliseconds(3000));
        /** @brief Calls a global function with string arguments; returns its string result. */
        Result<std::string> Call(const std::string& Function, const std::vector<std::string>& Args,
                                 std::chrono::milliseconds Timeout = std::chrono::milliseconds(1000));
        /** @brief Discards all loaded code (new player version). */
        Result<void> Reset();

        /**
         * @brief Which box is running: a new number each time one starts, 0 when none is (the next
         *        call starts one). Code loaded into box N is gone once this changes; CipherSolver
         *        uses it to re-adopt its prepared player after a timeout, crash or idle unbind.
         */
        std::uint64_t CurrentBox() const { return RunningBox.load(); }

        /**
         * @brief Android: the host that binds the isolated box (Engine::Create passes its own).
         *        Without one every call fails closed. Ignored on the desktop.
         */
        void SetPlatformHost(std::shared_ptr<IAndroidHost> Host);
        /** @brief Android: unbind the box after this long without a call (default 60 s). Ignored on the desktop. */
        void SetIdleTimeout(std::chrono::milliseconds Idle);

        /**
         * @brief The running child's token integrity RID (0x1000 = Low), starting it if needed.
         * @note For tests and diagnostics: verifies the isolation claim instead of assuming it.
         */
        Result<std::uint32_t> GetChildIntegrityRid();
        /** @brief True if the running child is inside our job object. */
        Result<bool> IsChildInJob();

        /** @brief What the running child's token and mitigations actually are (tests, diagnostics). */
        struct Isolation {
            /** Runs in an AppContainer. */
            bool bAppContainer = false;
            /** Capabilities granted to the container (0 = no network, no library/profile access). */
            std::uint32_t CapabilityCount = 0;
            /** Creating child processes is blocked. */
            bool bChildProcessesBlocked = false;
            /** Only Microsoft-signed DLLs can load. */
            bool bMicrosoftSignedOnly = false;
            /** The job's JOB_OBJECT_LIMIT_* flags as Windows reports them (0 if it couldn't be read). */
            std::uint32_t JobLimitFlags = 0;
            /** The job's per-process memory cap in bytes. */
            std::uint64_t JobProcessMemoryLimit = 0;
            /** The job's active-process cap. */
            std::uint32_t JobActiveProcessLimit = 0;
            /** The job's JOB_OBJECT_UILIMIT_* flags. */
            std::uint32_t JobUiRestrictions = 0;

            // --- Android (ADR-0255): what the box reports about itself through the "inspect" op.
            // Trustworthy only before player code has run in that box (tests inspect a fresh one).

            /** The box's UID; an isolated one is 90000..99999 within its Android user. */
            std::uint32_t Uid = 0;
            /** The box's pid (a rebind must give a new process). */
            std::int32_t Pid = 0;
            /** /proc/self/status "Seccomp": 2 = filter mode; -1 when unread. */
            int SeccompMode = -1;
            /** /proc/self/status "Seccomp_filters" (kernel 5.9+); -1 when not reported. */
            int SeccompFilters = -1;
            /** /proc/self/status "NoNewPrivs". */
            bool bNoNewPrivs = false;
            /** The box installed its own seccomp baseline (ADR-0337). */
            bool bOwnSeccompFilter = false;
            /** errno of a socket(AF_UNIX) probe in the box; 0 means it worked. */
            int UnixSocketErrno = 0;
            /** errno of a socket(AF_INET) probe in the box; 0 means it worked. */
            int InetSocketErrno = 0;
            /** errno of opening the app's data folder from the box; 0 means it worked. */
            int AppDataErrno = 0;
        };
        /** @brief Reads the child's real isolation state (token, mitigations, job limits), starting it if needed. */
        Result<Isolation> Inspect();

        /**
         * @brief Tests only: asks the box to block natively for Sleep under a Timeout deadline, a
         *        wedge QuickJS's interrupt can't end, so the host timeout and the box's watchdog
         *        are what stop it. Debug-build boxes only; a release box answers "unknown op".
         */
        Result<void> StallForTest(std::chrono::milliseconds Sleep, std::chrono::milliseconds Timeout);

        /** @brief Default location: ytm-jsbox.exe next to the running executable. */
        static std::filesystem::path DefaultExePath();

    private:
        Result<std::string> Roundtrip(const std::string& RequestJson, std::chrono::milliseconds Timeout);
        Result<void> EnsureStarted();
        void Kill();

        struct Impl;
        std::unique_ptr<Impl> Pimpl;
        std::filesystem::path ExePath;
        std::mutex Mutex;
        std::uint64_t NextId = 0;
        /** Boxes started so far by this object. */
        std::uint64_t BoxStarts = 0;
        /** CurrentBox(): set on a start, 0 on Kill. */
        std::atomic<std::uint64_t> RunningBox{0};
    };
} // namespace unsignedhx
