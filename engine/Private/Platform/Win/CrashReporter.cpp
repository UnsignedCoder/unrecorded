#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/ProcessHardening.h"

#include <windows.h>
#include <dbghelp.h>

#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <format>
#include <mutex>
#include <string>
#include <vector>

#include "engine/Public/Core/Version.h"

#pragma comment(lib, "dbghelp.lib")

namespace unsignedhx::CrashReporter {

namespace {
    /** Serialises DbgHelp, which is single-threaded (CaptureThreadStack, ReleaseSymbols). */
    std::mutex SymbolsMutex;
    /** DbgHelp is initialised for CaptureThreadStack (guarded by SymbolsMutex). */
    bool bSymbolsLoaded = false;

    /** Where reports go; fixed at Install() so the handler doesn't touch std::filesystem. */
    std::array<wchar_t, MAX_PATH> ReportDirectory{};

    /**
     * Turns a C runtime failure (abort, std::terminate, a pure virtual call, an invalid
     * parameter) into a non-continuable SEH exception with our own code. Nothing in the app
     * catches SEH, so it reaches OnCrash like an access violation would, on the same thread,
     * with the failing call still on the stack. The CRT never gets to show its own dialog.
     */
    [[noreturn]] void RaiseCrash(const unsigned long Code) {
        RaiseException(Code, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        std::_Exit(3); // unreachable: RaiseException with a non-continuable code doesn't return
    }

    void OnAbortSignal(int) { RaiseCrash(AbortCode); }
    void OnPureCall() { RaiseCrash(PureCallCode); }
    void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) { RaiseCrash(InvalidParameterCode); }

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
        // CREATE_NEW + OPEN_REPARSE_POINT: a planted link at the name fails the open instead of being followed (M0-10).
        const HANDLE File = CreateFileW(Path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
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

std::string CaptureThreadStack(const unsigned long ThreadId, const int MaxFrames) {
    const HANDLE Thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, ThreadId);
    if (!Thread) {
        return "cannot open the thread";
    }
    std::string Out;
    // Everything that can allocate happens before the suspend or after the resume: a thread
    // suspended inside malloc holds the heap lock, and allocating here then deadlocks both
    // (seen live 2026-11-26: the first UI stall froze the app for good). So DbgHelp is set up
    // first, frames go into a fixed array, and the walk uses RtlVirtualUnwind, which unwinds
    // from the image's unwind data without touching the heap (StackWalk64 can allocate).
    // DbgHelp is only needed to name the frames, after the resume. Its symbol tables for Qt and
    // the GPU driver are large, so the caller frees them with ReleaseSymbols() once a report is
    // done (measured 2026-11-27: +96 MB private for the whole session otherwise, 9.7.2).
    const HANDLE Process = GetCurrentProcess();
    std::array<DWORD64, 128> Frames{};
    std::size_t FrameCount = 0;
    const std::size_t Limit = std::min<std::size_t>(Frames.size(), static_cast<std::size_t>(std::max(0, MaxFrames)));
    CONTEXT Context{};
    Context.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(Thread) == static_cast<DWORD>(-1)) {
        CloseHandle(Thread);
        return "cannot suspend the thread";
    }
    if (!GetThreadContext(Thread, &Context)) {
        ResumeThread(Thread);
        CloseHandle(Thread);
        return "cannot read the thread context";
    }
    while (FrameCount < Limit && Context.Rip != 0) {
        Frames[FrameCount++] = Context.Rip;
        DWORD64 ImageBase = 0;
        const PRUNTIME_FUNCTION Function = RtlLookupFunctionEntry(Context.Rip, &ImageBase, nullptr);
        if (!Function) {
            // A leaf function: the return address is on top of the stack.
            Context.Rip = *reinterpret_cast<const DWORD64*>(Context.Rsp);
            Context.Rsp += sizeof(DWORD64);
            continue;
        }
        PVOID HandlerData = nullptr;
        DWORD64 EstablisherFrame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, ImageBase, Context.Rip, Function, &Context, &HandlerData, &EstablisherFrame, nullptr);
    }
    ResumeThread(Thread);
    CloseHandle(Thread);
    const std::scoped_lock SymbolsLock(SymbolsMutex);
    if (!bSymbolsLoaded) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        bSymbolsLoaded = SymInitialize(Process, nullptr, TRUE) != FALSE;
    }
    alignas(SYMBOL_INFO) std::byte SymbolBuffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];
    for (std::size_t Index = 0; Index < FrameCount; ++Index) {
        const DWORD64 Address = Frames[Index];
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

void ReleaseSymbols() {
    const std::scoped_lock SymbolsLock(SymbolsMutex);
    if (!bSymbolsLoaded) {
        return;
    }
    SymCleanup(GetCurrentProcess());
    bSymbolsLoaded = false;
    // Hand the freed symbol tables back to Windows instead of keeping them as free heap.
    std::array<HANDLE, 64> Heaps{};
    const DWORD HeapCount = std::min<DWORD>(GetProcessHeaps(static_cast<DWORD>(Heaps.size()), Heaps.data()), static_cast<DWORD>(Heaps.size()));
    for (DWORD Index = 0; Index < HeapCount; ++Index) {
        HeapCompact(Heaps[Index], 0);
    }
}

std::string_view DescribeCode(const unsigned long Code) {
    switch (Code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error (file or disk read failed)";
        case 0xC0000374ul: return "heap corruption"; // STATUS_HEAP_CORRUPTION (ntstatus.h)
        case 0xC0000409ul: return "stack buffer overrun (security check)"; // STATUS_STACK_BUFFER_OVERRUN
        case AbortCode: return "abort() or std::terminate()";
        case PureCallCode: return "pure virtual function call";
        case InvalidParameterCode: return "invalid parameter passed to the C runtime";
        default: return "unhandled exception";
    }
}

std::string FormatHeader(const unsigned long Code, const void* Address) {
    return std::format("Unrecorded {} crashed: exception 0x{:08x} ({}) at {}\r\nOnly the call stack is recorded; no memory, cookies or files.\r\n\r\n",
                       EngineVersion, Code, DescribeCode(Code), Address);
}

void Install(const std::filesystem::path& Directory) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    const std::wstring Text = Directory.wstring();
    wcsncpy_s(ReportDirectory.data(), ReportDirectory.size(), Text.c_str(), _TRUNCATE);
    // dbghelp is delay-loaded (M9-08); load it now from System32 so the handler never has
    // to enter the loader in a crashed process.
    LoadSystemLibrary(L"dbghelp.dll");
    SetUnhandledExceptionFilter(&OnCrash);
    // C runtime failures become reports too (they never reach the filter on their own: the
    // CRT shows a dialog or calls __fastfail).
    std::signal(SIGABRT, &OnAbortSignal);
    std::set_terminate([] { RaiseCrash(AbortCode); });
    _set_purecall_handler(&OnPureCall);
    _set_invalid_parameter_handler(&OnInvalidParameter);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    // A stack overflow leaves no stack for the handler; keep 64 KB in reserve on this (the
    // main) thread, where the GUI and most deep recursion run.
    ULONG Guarantee = 64 * 1024;
    SetThreadStackGuarantee(&Guarantee);
}

} // namespace unsignedhx::CrashReporter
