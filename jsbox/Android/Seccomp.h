#pragma once
// The jsbox's seccomp-bpf baseline (ADR-0255, ADR-0337): installed by the isolated `:jsbox` process
// on itself, with TSYNC, after it receives its socket and before any JavaScript runs.

#include <string>

#include <nlohmann/json.hpp>

namespace unsignedhx::jsbox {

    /**
     * @brief Sets no_new_privs and installs the baseline filter on every thread (TSYNC).
     *
     * `socket` and `socketpair` fail with EPERM (so a probe, or an escaped script, just gets an
     * error); exec, ptrace, `process_vm_*`, bpf, perf, userfaultfd, the key calls, the mount
     * family, namespaces, module and kexec calls, io_uring and calls from a foreign syscall ABI
     * raise SIGSYS, whose handler `_exit`s. Everything else passes on to Android's own app filter.
     * @return 0, or the errno of the step that failed (the box then runs on process isolation alone).
     */
    int InstallBaselineFilter();

    /** @brief True once InstallBaselineFilter succeeded in this process. */
    bool HasBaselineFilter();

    /**
     * @brief What the box can see of its own walls, for `{"op":"inspect"}` (Inspect() in the engine):
     *        uid, pid, the Seccomp, NoNewPrivs and Seccomp_filters lines of /proc/self/status,
     *        whether our filter is in, and live probes: `socket(AF_UNIX)`, `socket(AF_INET)` and
     *        opening the app's data folder (DataDir), each with its errno.
     */
    nlohmann::json DescribeIsolation(const std::string& DataDir);

} // namespace unsignedhx::jsbox
