#include "engine/Public/Core/CrashReporter.h"

#include <windows.h>
#include <dbghelp.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "dbghelp.lib")

namespace unsignedhx::CrashReporter {

namespace {
    /** Where reports go; fixed at Install() so the handler doesn't touch std::filesystem. */
    std::array<wchar_t, MAX_PATH> ReportDirectory{};

    void WriteText(HANDLE File, const std::string& Text) {
        DWORD Written = 0;
        WriteFile(File, Text.data(), static_cast<DWORD>(Text.size()), &Written, nullptr);
    }

    LONG WINAPI OnCrash(EXCEPTION_POINTERS* Info) {
        static volatile LONG bInside = 0;
        if (InterlockedExchange(&bInside, 1) != 0) {
            return EXCEPTION_CONTINUE_SEARCH; // a crash inside the handler: let Windows take it
        }
        SYSTEMTIME Now;
        GetLocalTime(&Now);
        wchar_t Path[MAX_PATH * 2];
        swprintf_s(Path, L"%s\\crash-%04u%02u%02u-%02u%02u%02u.txt", ReportDirectory.data(), Now.wYear, Now.wMonth, Now.wDay, Now.wHour, Now.wMinute,
                   Now.wSecond);
        const HANDLE File = CreateFileW(Path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (File == INVALID_HANDLE_VALUE) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        WriteText(File, FormatHeader(Info->ExceptionRecord->ExceptionCode, Info->ExceptionRecord->ExceptionAddress));

        const HANDLE Process = GetCurrentProcess();
        const HANDLE Thread = GetCurrentThread();
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        SymInitialize(Process, nullptr, TRUE); // searches next to the exe for its PDB
        CONTEXT Context = *Info->ContextRecord;
        STACKFRAME64 Frame{};
        Frame.AddrPC.Offset = Context.Rip;
        Frame.AddrPC.Mode = AddrModeFlat;
        Frame.AddrFrame.Offset = Context.Rbp;
        Frame.AddrFrame.Mode = AddrModeFlat;
        Frame.AddrStack.Offset = Context.Rsp;
        Frame.AddrStack.Mode = AddrModeFlat;
        alignas(SYMBOL_INFO) std::byte SymbolBuffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
        for (int Depth = 0; Depth < 48; ++Depth) {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, Process, Thread, &Frame, &Context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
                Frame.AddrPC.Offset == 0) {
                break;
            }
            auto* Symbol = reinterpret_cast<SYMBOL_INFO*>(SymbolBuffer);
            Symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            Symbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 Displacement = 0;
            std::string Line = std::format("#{:02} 0x{:016x} ", Depth, Frame.AddrPC.Offset);
            IMAGEHLP_MODULE64 Module{sizeof(IMAGEHLP_MODULE64)};
            if (SymGetModuleInfo64(Process, Frame.AddrPC.Offset, &Module)) {
                Line += std::string(Module.ModuleName) + "!";
            }
            if (SymFromAddr(Process, Frame.AddrPC.Offset, &Displacement, Symbol)) {
                Line += std::string(Symbol->Name, Symbol->NameLen);
            }
            IMAGEHLP_LINE64 Source{sizeof(IMAGEHLP_LINE64)};
            DWORD LineDisplacement = 0;
            if (SymGetLineFromAddr64(Process, Frame.AddrPC.Offset, &LineDisplacement, &Source)) {
                // File name only: full paths would name the user's folders.
                std::string FileName = Source.FileName ? Source.FileName : "";
                if (const std::size_t Slash = FileName.find_last_of("\\/"); Slash != std::string::npos) {
                    FileName = FileName.substr(Slash + 1);
                }
                Line += std::format(" ({}:{})", FileName, Source.LineNumber);
            }
            WriteText(File, Line + "\r\n");
        }
        SymCleanup(Process);
        FlushFileBuffers(File);
        CloseHandle(File);
        return EXCEPTION_CONTINUE_SEARCH; // Windows Error Reporting still records the crash
    }
} // namespace

namespace {
    /**
     * Unwinds a suspended thread's stack into PCs without taking any user-mode lock: only
     * RtlLookupFunctionEntry/RtlVirtualUnwind (the image's .pdata) and plain stack reads, inside
     * SEH. dbghelp (StackWalk64 + SymFunctionTableAccess64) loads symbols and allocates on the way,
     * and if the suspended thread held the heap or loader lock that deadlocked both threads: the
     * GUI thread stayed suspended forever (the app started with no window, 2026-11-26).
     * @return Number of PCs written to Out.
     */
    int UnwindSuspended(CONTEXT Context, DWORD64* Out, const int MaxFrames, const DWORD64 StackLow, const DWORD64 StackHigh) {
        int Count = 0;
        __try {
            while (Count < MaxFrames && Context.Rip != 0) {
                Out[Count++] = Context.Rip;
                DWORD64 ImageBase = 0;
                PRUNTIME_FUNCTION Function = RtlLookupFunctionEntry(Context.Rip, &ImageBase, nullptr);
                if (Function) {
                    PVOID HandlerData = nullptr;
                    DWORD64 EstablisherFrame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, ImageBase, Context.Rip, Function, &Context, &HandlerData, &EstablisherFrame, nullptr);
                } else {
                    // A leaf function (or code without unwind data, like JIT output): the return
                    // address is on top of the stack. Only trust it inside the thread's stack.
                    if (Context.Rsp < StackLow || Context.Rsp + sizeof(DWORD64) > StackHigh) {
                        break;
                    }
                    Context.Rip = *reinterpret_cast<const DWORD64*>(Context.Rsp);
                    Context.Rsp += sizeof(DWORD64);
                }
                if (Context.Rsp < StackLow || Context.Rsp >= StackHigh) {
                    break;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // A bad frame ends the walk; what we have so far is still useful.
        }
        return Count;
    }
} // namespace

std::string CaptureThreadStack(const unsigned long ThreadId, const int MaxFrames) {
    // Everything that allocates or takes locks happens before the thread is suspended or after
    // it is resumed: a suspended thread may hold the heap, loader or dbghelp lock.
    const HANDLE Process = GetCurrentProcess();
    static std::once_flag SymbolsReady;
    std::call_once(SymbolsReady, [Process] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        SymInitialize(Process, nullptr, TRUE);
    });
    std::vector<DWORD64> Frames(static_cast<std::size_t>(std::max(MaxFrames, 1)));
    const HANDLE Thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, ThreadId);
    if (!Thread) {
        return "cannot open the thread";
    }
    std::string Out;
    if (SuspendThread(Thread) == static_cast<DWORD>(-1)) {
        CloseHandle(Thread);
        return "cannot suspend the thread";
    }
    CONTEXT Context{};
    Context.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(Thread, &Context)) {
        ResumeThread(Thread);
        CloseHandle(Thread);
        return "cannot read the thread context";
    }
    // The stack's reserved region bounds every read (VirtualQuery is a plain system call).
    MEMORY_BASIC_INFORMATION Region{};
    DWORD64 StackLow = 0;
    DWORD64 StackHigh = 0;
    if (VirtualQuery(reinterpret_cast<LPCVOID>(Context.Rsp), &Region, sizeof(Region)) != 0) {
        StackLow = reinterpret_cast<DWORD64>(Region.AllocationBase);
        StackHigh = reinterpret_cast<DWORD64>(Region.BaseAddress) + Region.RegionSize;
    }
    const int Count = StackHigh > StackLow ? UnwindSuspended(Context, Frames.data(), static_cast<int>(Frames.size()), StackLow, StackHigh) : 0;
    ResumeThread(Thread);
    CloseHandle(Thread);
    Frames.resize(static_cast<std::size_t>(Count));
    alignas(SYMBOL_INFO) std::byte SymbolBuffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
    for (const DWORD64 Address : Frames) {
        auto* Symbol = reinterpret_cast<SYMBOL_INFO*>(SymbolBuffer);
        Symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        Symbol->MaxNameLen = MAX_SYM_NAME;
        DWORD64 Displacement = 0;
        std::string Line = "  ";
        IMAGEHLP_MODULE64 Module{sizeof(IMAGEHLP_MODULE64)};
        if (SymGetModuleInfo64(Process, Address, &Module)) {
            Line += std::string(Module.ModuleName) + "!";
        }
        Line += SymFromAddr(Process, Address, &Displacement, Symbol) ? std::string(Symbol->Name, Symbol->NameLen) : std::format("0x{:x}", Address);
        IMAGEHLP_LINE64 Source{sizeof(IMAGEHLP_LINE64)};
        DWORD LineDisplacement = 0;
        if (SymGetLineFromAddr64(Process, Address, &LineDisplacement, &Source) && Source.FileName) {
            std::string FileName = Source.FileName;
            if (const std::size_t Slash = FileName.find_last_of("\\/"); Slash != std::string::npos) {
                FileName = FileName.substr(Slash + 1);
            }
            Line += std::format(" ({}:{})", FileName, Source.LineNumber);
        }
        Out += Line + "\n";
    }
    return Out.empty() ? std::string("no frames") : Out;
}

std::string FormatHeader(const unsigned long Code, const void* Address) {
    return std::format("Unrecorded crashed: exception 0x{:08x} at {}\r\nOnly the call stack is recorded; no memory, cookies or files.\r\n\r\n",
                       Code, Address);
}

void Install(const std::filesystem::path& Directory) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    const std::wstring Text = Directory.wstring();
    wcsncpy_s(ReportDirectory.data(), ReportDirectory.size(), Text.c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(&OnCrash);
}

} // namespace unsignedhx::CrashReporter
