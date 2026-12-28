#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Runs third-party JavaScript (YouTube's cipher/n-param snippets) out of process
     *        (ADR-0010) in a capability-less AppContainer (ADR-0010b).
     *
     * The child (`ytm-jsbox.exe`) is launched with:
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
        };
        /** @brief Reads the child's real isolation state (token, mitigations, job limits), starting it if needed. */
        Result<Isolation> Inspect();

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
    };
} // namespace unsignedhx
