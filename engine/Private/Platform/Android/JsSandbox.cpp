#include "engine/Public/Stream/JsSandbox.h"

// Android half of JsSandbox (ADR-0255, ADR-0338): the engine's client of the isolated
// `JsBoxService`. One box = one `:jsbox` process, bound by IAndroidHost::AttachJsBox under the
// instance name "jsbox_<n>" with the child end of an AF_UNIX socketpair; the engine keeps the
// other end and speaks the shared JSON-lines protocol (jsbox/JsBoxLoop.h) on it.
//
//  - A reply later than the call's timeout (+500 ms), a closed socket (the box's watchdog, a
//    seccomp kill, the memory limit, a low-memory kill) or a reply over 16 MB unbinds the box;
//    the next call binds "jsbox_<n+1>", a fresh process.
//  - IdleAfter (60 s) without a call unbinds it too: the measured 176 MB peak shouldn't stay
//    resident on a phone. The solver's per-player cache (CipherSolver) makes the restart cheap.
//  - Unbind before closing our end: a bound service whose process exits would be restarted.

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <format>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "engine/Private/Stream/JsBoxReply.h"
#include "engine/Public/Api/IAndroidHost.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"

namespace unsignedhx {

namespace {
    using Clock = std::chrono::steady_clock;

    /** How much later than the call's own deadline the host gives up (the box's watchdog waits 1 s). */
    constexpr std::chrono::milliseconds HostGrace{500};
    /** Replies larger than this end the box (a prepared player is about 3 MB). */
    constexpr std::size_t MaxReplyBytes = 16 * 1024 * 1024;
    /** Boxes bound so far by any JsSandbox in this process: instance names are never reused. */
    std::atomic<std::uint64_t> Generation{0};

    int RemainingMs(const Clock::time_point Deadline) {
        const auto Left = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - Clock::now()).count();
        return Left <= 0 ? 0 : static_cast<int>(std::min<long long>(Left, 60'000));
    }
} // namespace

struct JsSandbox::Impl {
    /** Binds and unbinds boxes; null until SetPlatformHost (every call then fails closed). */
    std::shared_ptr<IAndroidHost> Host;
    /** Our end of the current box's socket; -1 when no box is bound. */
    int Fd = -1;
    /** The bound instance's name. */
    std::string Instance;
    /** Bytes read past the last reply line. */
    std::string Buffer;
    /** When the last call finished. */
    Clock::time_point LastUse;
    /** Unbind after this long idle. */
    std::chrono::milliseconds IdleAfter{60'000};
    /** Wakes the idle watcher (a bind, a new timeout, shutdown); waits on JsSandbox::Mutex. */
    std::condition_variable Wake;
    bool bStopping = false;
    std::thread IdleWatcher;
};

JsSandbox::JsSandbox(std::filesystem::path InExePath) : Pimpl(std::make_unique<Impl>()), ExePath(std::move(InExePath)) {}

JsSandbox::~JsSandbox() {
    {
        std::scoped_lock Lock(Mutex);
        Kill();
        Pimpl->bStopping = true;
    }
    Pimpl->Wake.notify_all();
    if (Pimpl->IdleWatcher.joinable()) {
        Pimpl->IdleWatcher.join();
    }
}

std::filesystem::path JsSandbox::DefaultExePath() {
    // No executable on Android: the box is a service. The app installs the solver (ejs/) from its
    // assets next to this name (JsBoxAssets.kt), so CipherSolver::DefaultSolverDir() finds it.
    return Paths::GetNoBackupDir() / "jsbox" / "libytm_jsbox.so";
}

void JsSandbox::SetPlatformHost(std::shared_ptr<IAndroidHost> Host) {
    std::scoped_lock Lock(Mutex);
    Kill();
    Pimpl->Host = std::move(Host);
}

void JsSandbox::SetIdleTimeout(const std::chrono::milliseconds Idle) {
    {
        std::scoped_lock Lock(Mutex);
        Pimpl->IdleAfter = Idle.count() > 0 ? Idle : std::chrono::milliseconds(1);
    }
    Pimpl->Wake.notify_all();
}

void JsSandbox::Kill() {
    if (Pimpl->Fd < 0) {
        return;
    }
    if (Pimpl->Host) {
        Pimpl->Host->DetachJsBox(Pimpl->Instance); // first: a bound service whose process ends is restarted
    }
    close(Pimpl->Fd); // the box reads end of input and exits
    Pimpl->Fd = -1;
    Pimpl->Buffer.clear();
    RunningBox = 0;
    YTM_LOG(LogStream, Debug, "JS sandbox {} unbound", Pimpl->Instance);
}

Result<void> JsSandbox::EnsureStarted() {
    if (Pimpl->Fd >= 0) {
        return {};
    }
    if (!Pimpl->Host) {
        return MakeError(ErrorCode::InvalidState, "no platform host for the JS sandbox");
    }
    int Pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, Pair) != 0) {
        return MakeError(ErrorCode::IoError, std::format("socketpair failed ({})", errno));
    }
    // bindIsolatedService allows only [A-Za-z0-9_.] in instance names.
    const std::string Instance = std::format("jsbox_{}", ++Generation);
    // The host owns Pair[1] from here on, success or not.
    if (Result<void> Attached = Pimpl->Host->AttachJsBox(Instance, Pair[1]); !Attached) {
        close(Pair[0]);
        Pimpl->Host->DetachJsBox(Instance);
        YTM_LOG(LogStream, Warning, "JS sandbox could not start: {}", Attached.error().ToString());
        return std::unexpected(Attached.error());
    }
    Pimpl->Fd = Pair[0];
    Pimpl->Instance = Instance;
    Pimpl->Buffer.clear();
    Pimpl->LastUse = Clock::now();
    RunningBox = ++BoxStarts;
    if (!Pimpl->IdleWatcher.joinable()) {
        Pimpl->IdleWatcher = std::thread([this] {
            std::unique_lock Lock(Mutex);
            while (!Pimpl->bStopping) {
                if (Pimpl->Fd < 0) {
                    Pimpl->Wake.wait(Lock);
                    continue;
                }
                const Clock::time_point Due = Pimpl->LastUse + Pimpl->IdleAfter;
                if (Clock::now() >= Due) {
                    YTM_LOG(LogStream, Debug, "JS sandbox idle for {} ms; unbinding", Pimpl->IdleAfter.count());
                    Kill();
                    continue;
                }
                Pimpl->Wake.wait_until(Lock, Due);
            }
        });
    } else {
        Pimpl->Wake.notify_all();
    }
    YTM_LOG(LogStream, Debug, "JS sandbox {} bound (isolated service)", Instance);
    return {};
}

Result<std::string> JsSandbox::Roundtrip(const std::string& RequestJson, const std::chrono::milliseconds Timeout) {
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    const auto Deadline = Clock::now() + Timeout + HostGrace;
    const auto Fail = [this](const ErrorCode Code, const std::string& Why) -> Result<std::string> {
        YTM_LOG(LogStream, Warning, "JS sandbox {}: {}; unbinding, the next call binds a fresh one", Pimpl->Instance, Why);
        Kill();
        return MakeError(Code, "jsbox " + Why);
    };

    // Requests can be megabytes; a box that stops reading must not block us past the deadline.
    const std::string Line = RequestJson + "\n";
    std::size_t Sent = 0;
    while (Sent < Line.size()) {
        pollfd Wait{Pimpl->Fd, POLLOUT, 0};
        const int Ready = poll(&Wait, 1, RemainingMs(Deadline));
        if (Ready < 0 && errno == EINTR) {
            continue;
        }
        if (Ready == 0) {
            return Fail(ErrorCode::Timeout, "did not accept the request");
        }
        const ssize_t Wrote = send(Pimpl->Fd, Line.data() + Sent, Line.size() - Sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (Wrote < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (Ready < 0 || Wrote <= 0) {
            return Fail(ErrorCode::IoError, "exited (crash, watchdog or memory limit)");
        }
        Sent += static_cast<std::size_t>(Wrote);
    }

    // Read until a full line arrives or the deadline passes (the box's own deadline fires first;
    // this catches a wedged, killed or compromised box).
    while (true) {
        if (const std::size_t NewLine = Pimpl->Buffer.find('\n'); NewLine != std::string::npos) {
            std::string Reply = Pimpl->Buffer.substr(0, NewLine);
            Pimpl->Buffer.erase(0, NewLine + 1);
            Pimpl->LastUse = Clock::now();
            return Reply;
        }
        pollfd Wait{Pimpl->Fd, POLLIN, 0};
        const int Ready = poll(&Wait, 1, RemainingMs(Deadline));
        if (Ready < 0 && errno == EINTR) {
            continue;
        }
        if (Ready == 0) {
            return Fail(ErrorCode::Timeout, "timed out");
        }
        char Chunk[64 * 1024];
        const ssize_t Got = Ready < 0 ? -1 : recv(Pimpl->Fd, Chunk, sizeof(Chunk), MSG_DONTWAIT);
        if (Got < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (Got <= 0) {
            return Fail(ErrorCode::IoError, "exited (crash, watchdog or memory limit)");
        }
        Pimpl->Buffer.append(Chunk, static_cast<std::size_t>(Got));
        if (Pimpl->Buffer.size() > MaxReplyBytes) {
            return Fail(ErrorCode::IoError, "reply too large");
        }
    }
}

Result<void> JsSandbox::Load(const std::string& Source, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "load"}, {"source", Source}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    const JsBoxReply::Parsed Parsed = JsBoxReply::Parse(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "JS load failed: " + Parsed.Error);
    }
    return {};
}

Result<std::string> JsSandbox::Call(const std::string& Function, const std::vector<std::string>& Args, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "call"}, {"fn", Function}, {"args", Args}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    JsBoxReply::Parsed Parsed = JsBoxReply::Parse(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "JS call failed: " + Parsed.Error);
    }
    return std::move(Parsed.Value);
}

Result<void> JsSandbox::Reset() {
    std::scoped_lock Lock(Mutex);
    Result<std::string> Reply = Roundtrip(nlohmann::json({{"id", ++NextId}, {"op", "reset"}}).dump(), std::chrono::milliseconds(1000));
    return Reply ? Result<void>{} : std::unexpected(Reply.error());
}

Result<void> JsSandbox::StallForTest(const std::chrono::milliseconds Sleep, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "stall"}, {"ms", Sleep.count()}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    const JsBoxReply::Parsed Parsed = JsBoxReply::Parse(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "stall refused: " + Parsed.Error);
    }
    return {};
}

Result<std::uint32_t> JsSandbox::GetChildIntegrityRid() { return MakeError(ErrorCode::InvalidState, "integrity levels are Windows only"); }
Result<bool> JsSandbox::IsChildInJob() { return MakeError(ErrorCode::InvalidState, "job objects are Windows only"); }

Result<JsSandbox::Isolation> JsSandbox::Inspect() {
    std::scoped_lock Lock(Mutex);
    Result<std::string> Reply = Roundtrip(nlohmann::json({{"id", ++NextId}, {"op", "inspect"}}).dump(), std::chrono::milliseconds(2000));
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    const JsBoxReply::Parsed Parsed = JsBoxReply::Parse(*Reply);
    if (!Parsed.bOk || !Parsed.Result.is_object()) {
        return MakeError(ErrorCode::ParseError, "jsbox inspect failed: " + Parsed.Error);
    }
    const nlohmann::json& R = Parsed.Result;
    const auto Number = [&R](const char* Key, const long long Default) -> long long {
        const auto It = R.find(Key);
        return It != R.end() && It->is_number_integer() ? It->get<long long>() : Default;
    };
    Isolation Out;
    Out.Uid = static_cast<std::uint32_t>(Number("uid", 0));
    Out.Pid = static_cast<std::int32_t>(Number("pid", 0));
    Out.SeccompMode = static_cast<int>(Number("seccomp", -1));
    Out.SeccompFilters = static_cast<int>(Number("seccomp_filters", -1));
    Out.bNoNewPrivs = Number("no_new_privs", 0) == 1;
    const auto Own = R.find("own_filter");
    Out.bOwnSeccompFilter = Own != R.end() && Own->is_boolean() && Own->get<bool>();
    Out.UnixSocketErrno = static_cast<int>(Number("socket_unix_errno", 0));
    Out.InetSocketErrno = static_cast<int>(Number("socket_inet_errno", 0));
    Out.AppDataErrno = static_cast<int>(Number("app_data_errno", 0));
    return Out;
}

} // namespace unsignedhx
