// The jsbox request loop (JsBoxLoop.h). Runs YouTube's signature / n-parameter snippets so the
// engine process never executes third-party JavaScript. QuickJS is built without the libc
// (std/os) modules and no host functions are exposed: in here, JS has no file, network or OS
// access. Where the loop runs supplies the outer walls: a capability-less AppContainer in a job
// on Windows (ADR-0010b), an isolated-UID service with a seccomp filter on Android (ADR-0255).

#include "jsbox/JsBoxLoop.h"

#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "jsbox/JsBoxIo.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <quickjs.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace unsignedhx::jsbox {

namespace {
    using Clock = std::chrono::steady_clock;

    /** Milliseconds on the steady clock, for the watchdog's atomic. */
    long long NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

    /** The current operation's deadline; read by the interrupt handler and the watchdog. */
    struct OpClock {
        /** Interrupt deadline of the running operation. */
        Clock::time_point Deadline;
        /** Steady-clock ms after which the watchdog ends the process; 0 while idle. */
        std::atomic<long long> WatchdogAtMs{0};
    };

    /** Interrupt handler: aborts scripts that run past the per-operation deadline. */
    int OnInterrupt(JSContext*, void* Opaque) { // quickjs-ng 0.18 passes the context, not the runtime
        return Clock::now() > static_cast<OpClock*>(Opaque)->Deadline ? 1 : 0;
    }

    /**
     * Ends the process when an operation outlives its deadline by the grace (native code the
     * interrupt can't reach, ADR-0255). The engine sees the socket close and binds a fresh box.
     */
    class Watchdog {
    public:
        Watchdog(OpClock& InClock, const std::chrono::milliseconds Grace) : Clock(InClock) {
            if (Grace.count() <= 0) {
                return;
            }
            Thread = std::thread([this] {
                while (!bStop.load()) {
                    const long long At = Clock.WatchdogAtMs.load();
                    if (At != 0 && NowMs() > At) {
                        std::_Exit(WatchdogExitCode);
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                }
            });
        }
        ~Watchdog() {
            bStop = true;
            if (Thread.joinable()) {
                Thread.join();
            }
        }
        Watchdog(const Watchdog&) = delete;
        Watchdog& operator=(const Watchdog&) = delete;

    private:
        OpClock& Clock;
        std::atomic<bool> bStop{false};
        std::thread Thread;
    };

    /** Splits a descriptor's bytes into lines; drains a line that is too long instead of keeping it. */
    class LineReader {
    public:
        LineReader(const int InFd, const std::size_t InMaxLine) : Fd(InFd), MaxLine(InMaxLine) {}

        /** Next line (without '\n' or a trailing '\r'); false at end of input. bTooLarge = the line was dropped. */
        bool Next(std::string& Line, bool& bTooLarge) {
            bTooLarge = false;
            bool bDraining = false;
            while (true) {
                const std::size_t NewLine = Buffer.find('\n', Scanned);
                if (NewLine != std::string::npos) {
                    if (bDraining) {
                        Buffer.erase(0, NewLine + 1);
                        Scanned = 0;
                        bTooLarge = true;
                        Line.clear();
                        return true;
                    }
                    Line.assign(Buffer, 0, NewLine);
                    Buffer.erase(0, NewLine + 1);
                    Scanned = 0;
                    if (!Line.empty() && Line.back() == '\r') {
                        Line.pop_back();
                    }
                    if (Line.size() > MaxLine) {
                        Line.clear();
                        bTooLarge = true;
                    }
                    return true;
                }
                Scanned = Buffer.size();
                if (Buffer.size() > MaxLine) {
                    bDraining = true; // keep reading to the end of this line, without keeping it
                    Buffer.clear();
                    Scanned = 0;
                }
                char Chunk[64 * 1024];
                const long Got = ReadSome(Fd, Chunk, sizeof(Chunk));
                if (Got <= 0) {
                    return false;
                }
                Buffer.append(Chunk, static_cast<std::size_t>(Got));
            }
        }

    private:
        int Fd;
        std::size_t MaxLine;
        std::string Buffer;
        std::size_t Scanned = 0;
    };

    std::string ExceptionText(JSContext* Ctx) {
        JSValue Exception = JS_GetException(Ctx);
        const char* Text = JS_ToCString(Ctx, Exception);
        std::string Out = Text ? Text : "unknown JS exception";
        JS_FreeCString(Ctx, Text);
        JS_FreeValue(Ctx, Exception);
        return Out;
    }

    // Type-checked request fields: json::value() throws type_error on a key with the wrong
    // type, and an uncaught exception ended the box (ADR-0238).

    /** Key's string, or "" when missing or not a string. */
    std::string Text(const nlohmann::json& Request, const char* Key) {
        const auto It = Request.find(Key);
        return It != Request.end() && It->is_string() ? It->get<std::string>() : std::string();
    }

    /** Key's integer clamped to [Min, Max], or Default when missing or not an integer. */
    long long Integer(const nlohmann::json& Request, const char* Key, const long long Default, const long long Min, const long long Max) {
        const auto It = Request.find(Key);
        if (It == Request.end() || !It->is_number_integer()) {
            return Default;
        }
        if (It->is_number_unsigned()) {
            const auto Value = It->get<unsigned long long>();
            return Value > static_cast<unsigned long long>(Max) ? Max : (static_cast<long long>(Value) < Min ? Min : static_cast<long long>(Value));
        }
        const long long Value = It->get<long long>();
        return Value < Min ? Min : (Value > Max ? Max : Value);
    }

    /** One QuickJS runtime and context with the loop's limits. */
    class Box {
    public:
        Box(const LoopOptions& InOptions, int InOut) : Options(InOptions), OutFd(InOut), Guard(Ops, InOptions.WatchdogGrace) {
            Runtime = JS_NewRuntime();
            if (!Runtime) {
                return;
            }
            JS_SetMemoryLimit(Runtime, Options.MemoryLimitBytes);
            JS_SetMaxStackSize(Runtime, Options.MaxStackBytes);
            JS_SetInterruptHandler(Runtime, &OnInterrupt, &Ops);
            Ctx = JS_NewContext(Runtime);
        }
        ~Box() {
            if (Ctx) {
                JS_FreeContext(Ctx);
            }
            if (Runtime) {
                JS_FreeRuntime(Runtime);
            }
        }
        Box(const Box&) = delete;
        Box& operator=(const Box&) = delete;

        bool Ok() const { return Ctx != nullptr; }

        /**
         * One reply line. Invalid UTF-8 (JS_ToCString writes a lone surrogate as its 3-byte form)
         * is replaced, not thrown: dump() throws by default, and nothing here catches (ADR-0238).
         */
        bool Reply(const nlohmann::json& Message) {
            return WriteAll(OutFd, Message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n");
        }

        /** Handles one request line; false when the reply couldn't be written or the box can't go on. */
        bool Handle(const std::string& Line) {
            const nlohmann::json Request = nlohmann::json::parse(Line, nullptr, false);
            if (Request.is_discarded() || !Request.is_object()) {
                return Reply({{"id", 0}, {"ok", false}, {"error", "malformed request"}});
            }
            // The engine numbers requests from 1 upwards; a non-integer id echoes as 0, an out-of-range one is clamped.
            const long long Id = Integer(Request, "id", 0, 0, 1LL << 53);
            const std::string Op = Text(Request, "op");
            if (Op == "load") {
                const std::string Source = Text(Request, "source");
                Begin(Integer(Request, "timeout_ms", 3000, 1, 600'000));
                JSValue Result = JS_Eval(Ctx, Source.c_str(), Source.size(), "<snippet>", JS_EVAL_TYPE_GLOBAL);
                End();
                const bool bWritten = JS_IsException(Result) ? Reply({{"id", Id}, {"ok", false}, {"error", ExceptionText(Ctx)}}) : Reply({{"id", Id}, {"ok", true}});
                JS_FreeValue(Ctx, Result);
                return bWritten;
            }
            if (Op == "call") {
                return Call(Request, Id);
            }
            if (Op == "reset") {
                // Fresh context: drop everything a previous player version defined.
                JS_FreeContext(Ctx);
                Ctx = JS_NewContext(Runtime);
                if (!Ctx) {
                    Reply({{"id", Id}, {"ok", false}, {"error", "out of memory"}});
                    return false;
                }
                return Reply({{"id", Id}, {"ok", true}});
            }
            if (Op == "inspect" && Options.Describe) {
                return Reply({{"id", Id}, {"ok", true}, {"result", Options.Describe()}});
            }
            if (Op == "stall" && Options.bTestOps) {
                // A wedge the interrupt handler can't stop: only the watchdog (or the host) ends it.
                Begin(Integer(Request, "timeout_ms", 1000, 1, 600'000));
                std::this_thread::sleep_for(std::chrono::milliseconds(Integer(Request, "ms", 0, 0, 600'000)));
                End();
                return Reply({{"id", Id}, {"ok", true}});
            }
            return Reply({{"id", Id}, {"ok", false}, {"error", "unknown op"}});
        }

    private:
        bool Call(const nlohmann::json& Request, const long long Id) {
            const std::string Name = Text(Request, "fn");
            JSValue Global = JS_GetGlobalObject(Ctx);
            JSValue Function = JS_GetPropertyStr(Ctx, Global, Name.c_str());
            bool bWritten = false;
            if (!JS_IsFunction(Ctx, Function)) {
                bWritten = Reply({{"id", Id}, {"ok", false}, {"error", "no such function: " + Name}});
            } else {
                std::vector<JSValue> Args;
                if (const auto It = Request.find("args"); It != Request.end() && It->is_array()) {
                    for (const auto& Arg : *It) {
                        const std::string S = Arg.is_string() ? Arg.get<std::string>() : Arg.dump();
                        Args.push_back(JS_NewStringLen(Ctx, S.c_str(), S.size()));
                    }
                }
                Begin(Integer(Request, "timeout_ms", 1000, 1, 600'000));
                JSValue Result = JS_Call(Ctx, Function, JS_UNDEFINED, static_cast<int>(Args.size()), Args.data());
                End();
                if (JS_IsException(Result)) {
                    bWritten = Reply({{"id", Id}, {"ok", false}, {"error", ExceptionText(Ctx)}});
                } else {
                    const char* Out = JS_ToCString(Ctx, Result);
                    bWritten = Reply({{"id", Id}, {"ok", true}, {"result", Out ? Out : ""}});
                    JS_FreeCString(Ctx, Out);
                }
                JS_FreeValue(Ctx, Result);
                for (JSValue& A : Args) {
                    JS_FreeValue(Ctx, A);
                }
            }
            JS_FreeValue(Ctx, Function);
            JS_FreeValue(Ctx, Global);
            return bWritten;
        }

        /** Starts an operation's clock: the interrupt deadline, and the watchdog's after the grace. */
        void Begin(const long long TimeoutMs) {
            Ops.Deadline = Clock::now() + std::chrono::milliseconds(TimeoutMs);
            if (Options.WatchdogGrace.count() > 0) {
                Ops.WatchdogAtMs = NowMs() + TimeoutMs + Options.WatchdogGrace.count();
            }
        }
        void End() { Ops.WatchdogAtMs = 0; }

        const LoopOptions& Options;
        int OutFd;
        OpClock Ops;
        Watchdog Guard;
        JSRuntime* Runtime = nullptr;
        JSContext* Ctx = nullptr;
    };
} // namespace

int RunJsBoxLoop(const int InFd, const int OutFd, const LoopOptions& Options) {
    Box TheBox(Options, OutFd);
    if (!TheBox.Ok()) {
        return 1; // out of memory before the first request: the engine sees the stream close and fails closed
    }
    LineReader Reader(InFd, Options.MaxLineBytes);
    std::string Line;
    bool bTooLarge = false;
    while (Reader.Next(Line, bTooLarge)) {
        const bool bGoOn = bTooLarge ? TheBox.Reply({{"id", 0}, {"ok", false}, {"error", "request too large"}}) : TheBox.Handle(Line);
        if (!bGoOn) {
            return 1;
        }
    }
    return 0;
}

int RunJsBoxLoop(const int Fd, const LoopOptions& Options) { return RunJsBoxLoop(Fd, Fd, Options); }

} // namespace unsignedhx::jsbox
