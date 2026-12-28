// ytm-jsbox: sandboxed JavaScript evaluator (ADR-0010b; out of process since ADR-0010).
//
// Runs YouTube's signature / n-parameter transform snippets so the engine process never
// executes third-party JavaScript. The engine launches this in a capability-less AppContainer
// (implicitly low integrity) inside a job object. In here, JS has no file/network/OS access:
// QuickJS is built without the libc (std/os) modules and no host functions are exposed.
//
// Protocol: one JSON object per line on stdin, one reply per line on stdout.
//   {"id":1,"op":"load","source":"..."}                 -> {"id":1,"ok":true}
//   {"id":2,"op":"call","fn":"name","args":["a","b"]}   -> {"id":2,"ok":true,"result":"..."}
//   errors                                              -> {"id":N,"ok":false,"error":"..."}

#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#pragma warning(push, 0)
#include <quickjs.h>
#pragma warning(pop)

namespace {
    constexpr std::size_t MaxLineBytes = 8 * 1024 * 1024;
    // Measured 2026-11-26: preprocessing a 2.7 MB base.js peaks at 176 MB (meriyah AST).
    constexpr std::size_t MemoryLimitBytes = 384ull * 1024 * 1024;

    std::chrono::steady_clock::time_point Deadline;

    /** Interrupt handler: aborts scripts that run past the per-operation deadline. */
    int OnInterrupt(JSContext*, void*) { // quickjs-ng 0.18 passes the context, not the runtime
        return std::chrono::steady_clock::now() > Deadline ? 1 : 0;
    }

    std::string ExceptionText(JSContext* Ctx) {
        JSValue Exception = JS_GetException(Ctx);
        const char* Text = JS_ToCString(Ctx, Exception);
        std::string Out = Text ? Text : "unknown JS exception";
        JS_FreeCString(Ctx, Text);
        JS_FreeValue(Ctx, Exception);
        return Out;
    }

    /**
     * One reply line. Invalid UTF-8 (JS_ToCString writes a lone surrogate as its 3-byte form)
     * is replaced, not thrown: dump() throws by default, and nothing here catches (ADR-0238).
     */
    void Reply(const nlohmann::json& Message) {
        std::cout << Message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << '\n' << std::flush;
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
} // namespace

int main() {
    std::ios::sync_with_stdio(false);
    JSRuntime* Runtime = JS_NewRuntime();
    if (!Runtime) {
        return 1; // out of memory before the first request: the engine sees the pipe close and fails closed
    }
    JS_SetMemoryLimit(Runtime, MemoryLimitBytes);
    JS_SetMaxStackSize(Runtime, 16 * 1024 * 1024); // must stay well under the 32 MB native stack (/STACK in CMake)
    JS_SetInterruptHandler(Runtime, &OnInterrupt, nullptr);
    JSContext* Ctx = JS_NewContext(Runtime);
    if (!Ctx) {
        JS_FreeRuntime(Runtime);
        return 1;
    }

    std::string Line;
    while (std::getline(std::cin, Line)) {
        if (Line.size() > MaxLineBytes) {
            Reply({{"id", 0}, {"ok", false}, {"error", "request too large"}});
            continue;
        }
        const nlohmann::json Request = nlohmann::json::parse(Line, nullptr, false);
        if (Request.is_discarded() || !Request.is_object()) {
            Reply({{"id", 0}, {"ok", false}, {"error", "malformed request"}});
            continue;
        }
        // The engine numbers requests from 1 upwards; a non-integer id echoes as 0, an out-of-range one is clamped.
        const long long Id = Integer(Request, "id", 0, 0, 1LL << 53);
        const std::string Op = Text(Request, "op");

        if (Op == "load") {
            const std::string Source = Text(Request, "source");
            Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(Integer(Request, "timeout_ms", 3000, 1, 600'000));
            JSValue Result = JS_Eval(Ctx, Source.c_str(), Source.size(), "<snippet>", JS_EVAL_TYPE_GLOBAL);
            if (JS_IsException(Result)) {
                Reply({{"id", Id}, {"ok", false}, {"error", ExceptionText(Ctx)}});
            } else {
                Reply({{"id", Id}, {"ok", true}});
            }
            JS_FreeValue(Ctx, Result);
        } else if (Op == "call") {
            const std::string Name = Text(Request, "fn");
            JSValue Global = JS_GetGlobalObject(Ctx);
            JSValue Function = JS_GetPropertyStr(Ctx, Global, Name.c_str());
            if (!JS_IsFunction(Ctx, Function)) {
                Reply({{"id", Id}, {"ok", false}, {"error", "no such function: " + Name}});
            } else {
                std::vector<JSValue> Args;
                if (Request.contains("args") && Request["args"].is_array()) {
                    for (const auto& Arg : Request["args"]) {
                        const std::string S = Arg.is_string() ? Arg.get<std::string>() : Arg.dump();
                        Args.push_back(JS_NewStringLen(Ctx, S.c_str(), S.size()));
                    }
                }
                Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(Integer(Request, "timeout_ms", 1000, 1, 600'000));
                JSValue Result = JS_Call(Ctx, Function, JS_UNDEFINED, static_cast<int>(Args.size()), Args.data());
                if (JS_IsException(Result)) {
                    Reply({{"id", Id}, {"ok", false}, {"error", ExceptionText(Ctx)}});
                } else {
                    const char* Text = JS_ToCString(Ctx, Result);
                    Reply({{"id", Id}, {"ok", true}, {"result", Text ? Text : ""}});
                    JS_FreeCString(Ctx, Text);
                }
                JS_FreeValue(Ctx, Result);
                for (JSValue& A : Args) { JS_FreeValue(Ctx, A); }
            }
            JS_FreeValue(Ctx, Function);
            JS_FreeValue(Ctx, Global);
        } else if (Op == "reset") {
            // Fresh context: drop everything a previous player version defined.
            JS_FreeContext(Ctx);
            Ctx = JS_NewContext(Runtime);
            Reply({{"id", Id}, {"ok", true}});
        } else {
            Reply({{"id", Id}, {"ok", false}, {"error", "unknown op"}});
        }
    }
    JS_FreeContext(Ctx);
    JS_FreeRuntime(Runtime);
    return 0;
}
