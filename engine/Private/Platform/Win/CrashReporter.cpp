#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/ProcessHardening.h"

#include <windows.h>
#include <dbghelp.h>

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
    const HANDLE Process = GetCurrentProcess();
    static std::once_flag SymbolsReady;
    std::call_once(SymbolsReady, [Process] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        SymInitialize(Process, nullptr, TRUE);
    });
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

std::string FormatHeader(const unsigned long Code, const void* Address) {
    return std::format("Unrecorded crashed: exception 0x{:08x} at {}\r\nOnly the call stack is recorded; no memory, cookies or files.\r\n\r\n",
                       Code, Address);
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
}

} // namespace unsignedhx::CrashReporter
