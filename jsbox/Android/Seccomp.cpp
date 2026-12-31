// The jsbox seccomp-bpf baseline (Seccomp.h, ADR-0255, ADR-0337).

#include "jsbox/Android/Seccomp.h"

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <fcntl.h>
#include <fstream>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <charconv>
#include <vector>

namespace unsignedhx::jsbox {

namespace {

#if defined(__x86_64__)
constexpr unsigned NativeArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr unsigned NativeArch = AUDIT_ARCH_AARCH64;
#else
#error "jsbox seccomp: unsupported ABI (Android ships arm64-v8a and x86_64 only, ADR-0260)"
#endif

/** Exit status after a denied call: 128 + SIGSYS, as a shell would show it. */
constexpr int DeniedExitCode = 128 + SIGSYS;

std::atomic<bool> bFilterIn{false};

/** Calls that fail with EPERM: no new sockets of any family. */
const std::vector<int>& RefusedCalls() {
    static const std::vector<int> Calls = {__NR_socket, __NR_socketpair};
    return Calls;
}

/**
 * Calls that end the process (SIGSYS): nothing the box needs, all of them escape or kernel surface.
 * Not userfaultfd: ART's concurrent-compacting GC (Android 14+) uses it in every app process.
 */
const std::vector<int>& FatalCalls() {
    static const std::vector<int> Calls = {
        __NR_execve, __NR_execveat, __NR_ptrace, __NR_process_vm_readv, __NR_process_vm_writev, __NR_bpf, __NR_perf_event_open,
        __NR_keyctl, __NR_add_key, __NR_request_key, __NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot,
        __NR_setns, __NR_unshare, __NR_kexec_load, __NR_init_module, __NR_finit_module, __NR_delete_module,
#ifdef __NR_kexec_file_load
        __NR_kexec_file_load,
#endif
#ifdef __NR_open_tree
        __NR_open_tree, __NR_move_mount, __NR_fsopen, __NR_fsconfig, __NR_fsmount, __NR_fspick,
#endif
#ifdef __NR_mount_setattr
        __NR_mount_setattr,
#endif
#ifdef __NR_io_uring_setup
        __NR_io_uring_setup, __NR_io_uring_enter, __NR_io_uring_register,
#endif
#ifdef __NR_pidfd_getfd
        __NR_pidfd_getfd,
#endif
#ifdef __NR_process_madvise
        __NR_process_madvise,
#endif
    };
    return Calls;
}

/** SIGSYS from our filter: leave at once (async-signal-safe). The engine sees the socket close. */
void OnDenied(int, siginfo_t*, void*) { _exit(DeniedExitCode); }

std::vector<sock_filter> BuildProgram() {
    std::vector<sock_filter> P;
    // A foreign ABI (x86_64's int 0x80 i386 entry) would bypass a table of native numbers: deny it all.
    P.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)));
    P.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, NativeArch, 1, 0));
    P.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    P.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)));
#if defined(__x86_64__)
    // The x32 ABI shares the arch value; its numbers carry bit 30.
    P.push_back(BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1));
    P.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
#endif
    for (const int Nr : RefusedCalls()) {
        P.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(Nr), 0, 1));
        P.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)));
    }
    for (const int Nr : FatalCalls()) {
        P.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(Nr), 0, 1));
        P.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP));
    }
    P.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    return P;
}

/** One "Key:\tvalue" line of /proc/self/status as a number, or -1 when the kernel doesn't report it. */
long StatusField(const std::string& Key) {
    std::ifstream In("/proc/self/status");
    for (std::string Line; std::getline(In, Line);) {
        if (Line.size() > Key.size() && Line.compare(0, Key.size(), Key) == 0 && Line[Key.size()] == ':') {
            const char* First = Line.data() + Key.size() + 1;
            const char* Last = Line.data() + Line.size();
            while (First < Last && (*First == ' ' || *First == '\t')) {
                ++First;
            }
            long Value = -1;
            return std::from_chars(First, Last, Value).ec == std::errc() ? Value : -1;
        }
    }
    return -1;
}

/** Tries to create a socket; the errno, or 0 when it worked (the socket is closed again). */
int SocketErrno(const int Family) {
    errno = 0;
    const int Fd = socket(Family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (Fd >= 0) {
        close(Fd);
        return 0;
    }
    return errno;
}

} // namespace

int InstallBaselineFilter() {
    struct sigaction Action {};
    Action.sa_sigaction = &OnDenied;
    Action.sa_flags = SA_SIGINFO;
    sigemptyset(&Action.sa_mask);
    if (sigaction(SIGSYS, &Action, nullptr) != 0) {
        return errno;
    }
    // Required for an unprivileged filter, and no exec could gain privileges anyway.
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        return errno;
    }
    std::vector<sock_filter> Program = BuildProgram();
    sock_fprog Prog{};
    Prog.len = static_cast<unsigned short>(Program.size());
    Prog.filter = Program.data();
    // TSYNC: every thread of the process (ART's and binder's included) gets the filter, or none does.
    const long Result = syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &Prog);
    if (Result != 0) {
        return Result > 0 ? EAGAIN : errno; // > 0: a thread that couldn't be synchronised
    }
    bFilterIn = true;
    return 0;
}

bool HasBaselineFilter() { return bFilterIn.load(); }

nlohmann::json DescribeIsolation(const std::string& DataDir) {
    nlohmann::json Out;
    Out["uid"] = static_cast<long long>(getuid());
    Out["pid"] = static_cast<long long>(getpid());
    Out["seccomp"] = StatusField("Seccomp");
    Out["no_new_privs"] = StatusField("NoNewPrivs");
    Out["seccomp_filters"] = StatusField("Seccomp_filters");
    Out["own_filter"] = HasBaselineFilter();
    Out["socket_unix_errno"] = SocketErrno(AF_UNIX);
    Out["socket_inet_errno"] = SocketErrno(AF_INET);
    int DataErrno = -1; // -1: no folder given
    if (!DataDir.empty()) {
        errno = 0;
        const int Fd = open(DataDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        DataErrno = Fd >= 0 ? 0 : errno;
        if (Fd >= 0) {
            close(Fd);
        }
    }
    Out["app_data_errno"] = DataErrno;
    return Out;
}

} // namespace unsignedhx::jsbox
