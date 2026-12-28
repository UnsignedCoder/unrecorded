// drift-meter: measures real audio drift between two app instances in a Jam (roadmap 10.8.2).
//
// Exit codes:
//   0  measured: at least one confident window
//   1  usage error (bad command or option)
//   2  input error (capture failed, unreadable WAV, too little audio, output file not writable)
//   3  no confident window (silence, different audio, or ambiguous throughout)

#include <windows.h>

#include <objbase.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tools/drift-meter/Analysis/DriftAnalyzer.h"
#include "tools/drift-meter/Analysis/DriftReportFormatter.h"
#include "tools/drift-meter/Analysis/SignalPrep.h"
#include "tools/drift-meter/Analysis/WavFile.h"
#include "tools/drift-meter/Capture/ProcessLoopbackCapture.h"

using namespace unsignedhx;

namespace {
    /** Exit code: measured. */
    constexpr int ExitOk = 0;
    /** Exit code: bad command line. */
    constexpr int ExitUsage = 1;
    /** Exit code: capture / file / analysis input failure. */
    constexpr int ExitInput = 2;
    /** Exit code: nothing confident to report. */
    constexpr int ExitNoConfidentWindow = 3;

    /** Set by the console control handler; the capture loop polls it. */
    std::atomic<bool> StopRequested{false};

    /** @brief Ctrl+C / Ctrl+Break end the capture early (the audio so far is still analysed). */
    BOOL WINAPI OnConsoleControl(const DWORD ControlType) {
        if (ControlType == CTRL_C_EVENT || ControlType == CTRL_BREAK_EVENT) {
            StopRequested.store(true);
            return TRUE;
        }
        return FALSE;
    }

    /** @brief Usage text. */
    void PrintHelp() {
        std::fputs(
            "drift-meter: measure audio drift between two running app instances (or two WAV files).\n"
            "\n"
            "Usage:\n"
            "  drift-meter capture --pid-a <pid> --pid-b <pid> --seconds <n> [options] [--write-wav <prefix>]\n"
            "  drift-meter wav <a.wav> <b.wav> [options]\n"
            "  drift-meter help\n"
            "\n"
            "Options:\n"
            "  --window-ms <ms>     analysis window length            (default 2000)\n"
            "  --hop-ms <ms>        step between windows              (default 1000)\n"
            "  --max-lag-ms <ms>    largest |lag| searched            (default 1000)\n"
            "  --min-peak <r>       reject windows with peak below r  (default 0.5)\n"
            "  --min-ratio <x>      reject peak/second-peak below x   (default 1.2)\n"
            "  --rate <hz>          working sample rate               (default 8000)\n"
            "  --pre-emphasis       sharpen peaks on bass-heavy, steady audio (less tolerant of drift inside a window)\n"
            "  --json <file>        also write a JSON report\n"
            "  --write-wav <prefix> capture only: save <prefix>-a.wav and <prefix>-b.wav (aligned, 48 kHz)\n"
            "\n"
            "Lag sign: lag > 0 means A plays LATER than B (A is behind); lag < 0 means A is ahead.\n"
            "capture uses WASAPI process loopback (documented from Windows build 20348): each PID's process tree is captured\n"
            "on one QPC clock. wav assumes both files were started at the same instant.\n"
            "Ctrl+C ends a capture early; the audio so far is analysed.\n"
            "\n"
            "Exit codes: 0 measured, 1 usage error, 2 input error, 3 no confident window.\n",
            stdout);
    }

    /** @brief UTF-8 from a UTF-16 command-line argument. */
    std::string Narrow(const std::wstring_view Wide) {
        if (Wide.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.data(), static_cast<int>(Wide.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    /** @brief UTF-8 form of a path. */
    std::string PathText(const std::filesystem::path& Path) {
        const std::u8string Utf8 = Path.u8string();
        return {reinterpret_cast<const char*>(Utf8.data()), Utf8.size()};
    }

    /** @brief Parses a whole argument as a finite number. */
    std::optional<double> ParseNumber(const std::wstring& Text) {
        if (Text.empty()) {
            return std::nullopt;
        }
        wchar_t* End = nullptr;
        const double Value = std::wcstod(Text.c_str(), &End);
        if (End != Text.c_str() + Text.size() || !std::isfinite(Value)) {
            return std::nullopt;
        }
        return Value;
    }

    /** @brief Everything the command line can say. */
    struct CommandLine {
        /** "capture" or "wav". */
        std::wstring Command;
        /** Positional arguments after the command (the two WAV paths). */
        std::vector<std::wstring> Positionals;
        /** --pid-a. */
        std::uint32_t PidA = 0;
        /** --pid-b. */
        std::uint32_t PidB = 0;
        /** --seconds. */
        double Seconds = 0.0;
        /** --json, empty when not given. */
        std::filesystem::path JsonPath;
        /** --write-wav prefix, empty when not given. */
        std::wstring WavPrefix;
        /** Analysis options. */
        DriftOptions Options;
    };

    /**
     * @brief Parses argv after the program name.
     * @return The parsed command line, or InvalidArgument naming the problem.
     */
    Result<CommandLine> ParseArguments(const std::vector<std::wstring>& Args) {
        CommandLine Line;
        if (Args.empty()) {
            return MakeError(ErrorCode::InvalidArgument, "missing command");
        }
        Line.Command = Args[0];
        for (std::size_t I = 1; I < Args.size(); ++I) {
            const std::wstring& Arg = Args[I];
            if (!Arg.starts_with(L"--")) {
                Line.Positionals.push_back(Arg);
                continue;
            }
            if (Arg == L"--pre-emphasis") {
                Line.Options.bPreEmphasis = true;
                continue;
            }
            if (I + 1 >= Args.size()) {
                return MakeError(ErrorCode::InvalidArgument, Narrow(Arg) + " needs a value");
            }
            const std::wstring& Value = Args[++I];
            if (Arg == L"--json") {
                Line.JsonPath = Value;
                continue;
            }
            if (Arg == L"--write-wav") {
                Line.WavPrefix = Value;
                continue;
            }
            const std::optional<double> Number = ParseNumber(Value);
            if (!Number) {
                return MakeError(ErrorCode::InvalidArgument, Narrow(Arg) + " needs a number, got '" + Narrow(Value) + "'");
            }
            if (Arg == L"--pid-a" || Arg == L"--pid-b") {
                if (*Number < 1 || *Number > 4294967295.0 || *Number != std::floor(*Number)) {
                    return MakeError(ErrorCode::InvalidArgument, Narrow(Arg) + " needs a process id");
                }
                (Arg == L"--pid-a" ? Line.PidA : Line.PidB) = static_cast<std::uint32_t>(*Number);
            } else if (Arg == L"--seconds") {
                Line.Seconds = *Number;
            } else if (Arg == L"--window-ms") {
                Line.Options.WindowMs = *Number;
            } else if (Arg == L"--hop-ms") {
                Line.Options.HopMs = *Number;
            } else if (Arg == L"--max-lag-ms") {
                Line.Options.MaxLagMs = *Number;
            } else if (Arg == L"--min-peak") {
                Line.Options.MinPeakCorrelation = *Number;
            } else if (Arg == L"--min-ratio") {
                Line.Options.MinPeakRatio = *Number;
            } else if (Arg == L"--rate") {
                Line.Options.WorkingRate = *Number;
            } else {
                return MakeError(ErrorCode::InvalidArgument, "unknown option " + Narrow(Arg));
            }
        }
        return Line;
    }

    /** @brief Prints an error to stderr. */
    void PrintError(const std::string& Message) {
        std::fprintf(stderr, "drift-meter: %s\n", Message.c_str());
    }

    /**
     * @brief Analyses two prepared inputs, prints the table, writes the JSON, and picks the exit code.
     */
    int AnalyzeAndReport(const PcmAudio& AudioA, const PcmAudio& AudioB, const CommandLine& Line, const DriftReportContext& Context) {
        const MonoSignal MonoA = SignalPrep::DownmixToMono(AudioA);
        const MonoSignal MonoB = SignalPrep::DownmixToMono(AudioB);
        Result<DriftReport> Report = DriftAnalyzer::Analyze(MonoA, MonoB, Line.Options);
        if (!Report) {
            PrintError(Report.error().Message);
            return ExitInput;
        }
        const std::string Table = DriftReportFormatter::FormatTable(*Report, Context);
        std::fwrite(Table.data(), 1, Table.size(), stdout);

        if (!Line.JsonPath.empty()) {
            std::ofstream Json(Line.JsonPath, std::ios::binary | std::ios::trunc);
            const std::string Text = DriftReportFormatter::FormatJson(*Report, Context);
            Json.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            if (!Json) {
                PrintError("cannot write " + PathText(Line.JsonPath));
                return ExitInput;
            }
            std::fprintf(stdout, "JSON report: %s\n", PathText(Line.JsonPath).c_str());
        }
        return Report->Summary.AcceptedCount > 0 ? ExitOk : ExitNoConfidentWindow;
    }

    /** @brief `drift-meter capture ...`. */
    int RunCapture(const CommandLine& Line) {
        if (Line.PidA == 0 || Line.PidB == 0 || Line.Seconds <= 0.0) {
            PrintError("capture needs --pid-a, --pid-b and --seconds");
            return ExitUsage;
        }
        if (!Line.Positionals.empty()) {
            PrintError("capture takes no positional arguments");
            return ExitUsage;
        }
        if (Line.PidA == Line.PidB) {
            std::fputs("note: A and B are the same process; this measures the tool's own alignment (expect ~0 ms)\n", stderr);
        }

        const HRESULT ComHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(ComHr)) {
            PrintError("CoInitializeEx failed");
            return ExitInput;
        }
        SetConsoleCtrlHandler(OnConsoleControl, TRUE);
        DualCaptureOptions Capture;
        Capture.PidA = Line.PidA;
        Capture.PidB = Line.PidB;
        Capture.Seconds = Line.Seconds;
        Capture.StopRequested = &StopRequested;
        auto Captured = ProcessLoopbackCapture::CaptureBoth(Capture);
        SetConsoleCtrlHandler(OnConsoleControl, FALSE);
        CoUninitialize();
        if (!Captured) {
            PrintError(Captured.error().Message);
            return ExitInput;
        }
        const LoopbackCaptureResult& A = Captured->first;
        const LoopbackCaptureResult& B = Captured->second;

        if (!Line.WavPrefix.empty()) {
            for (const auto& [Suffix, Stream] : {std::pair{L"-a.wav", &A}, std::pair{L"-b.wav", &B}}) {
                const std::filesystem::path Path = Line.WavPrefix + Suffix;
                if (Result<void> Written = WavFile::Write(Path, Stream->Audio, WavSampleFormat::Pcm16); !Written) {
                    PrintError(Written.error().Message);
                    return ExitInput;
                }
                std::fprintf(stdout, "wrote %s\n", PathText(Path).c_str());
            }
        }

        DriftReportContext Context;
        Context.Mode = "capture";
        Context.SourceA = A.Description;
        Context.SourceB = B.Description;
        for (const auto& [Prefix, Stream] : {std::pair{"a", &A}, std::pair{"b", &B}}) {
            const LoopbackCaptureStats& S = Stream->Stats;
            const std::string Key = Prefix;
            Context.Facts.emplace_back(Key + "_packets", static_cast<double>(S.Packets));
            Context.Facts.emplace_back(Key + "_silent_packets", static_cast<double>(S.SilentPackets));
            Context.Facts.emplace_back(Key + "_discontinuities", static_cast<double>(S.Discontinuities));
            Context.Facts.emplace_back(Key + "_timestamp_errors", static_cast<double>(S.TimestampErrors));
            Context.Facts.emplace_back(Key + "_timeline_corrections", static_cast<double>(S.TimelineCorrections));
            Context.Facts.emplace_back(Key + "_gap_ms", static_cast<double>(S.GapFrames) * 1000.0 / Stream->Audio.SampleRate);
        }
        return AnalyzeAndReport(A.Audio, B.Audio, Line, Context);
    }

    /** @brief `drift-meter wav a.wav b.wav ...`. */
    int RunWav(const CommandLine& Line) {
        if (Line.Positionals.size() != 2) {
            PrintError("wav needs exactly two files");
            return ExitUsage;
        }
        if (!Line.WavPrefix.empty() || Line.PidA != 0 || Line.PidB != 0) {
            PrintError("--write-wav, --pid-a and --pid-b only apply to capture");
            return ExitUsage;
        }
        const std::filesystem::path PathA = Line.Positionals[0];
        const std::filesystem::path PathB = Line.Positionals[1];
        Result<PcmAudio> AudioA = WavFile::Read(PathA);
        if (!AudioA) {
            PrintError(AudioA.error().Message);
            return ExitInput;
        }
        Result<PcmAudio> AudioB = WavFile::Read(PathB);
        if (!AudioB) {
            PrintError(AudioB.error().Message);
            return ExitInput;
        }
        DriftReportContext Context;
        Context.Mode = "wav";
        Context.SourceA = std::format("{} ({} Hz, {} ch)", PathText(PathA), AudioA->SampleRate, AudioA->Channels);
        Context.SourceB = std::format("{} ({} Hz, {} ch)", PathText(PathB), AudioB->SampleRate, AudioB->Channels);
        return AnalyzeAndReport(*AudioA, *AudioB, Line, Context);
    }
} // namespace

/** @brief Entry point: wide argv so paths with any characters survive. */
int wmain(const int Argc, wchar_t** Argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::wstring> Args(Argv + 1, Argv + Argc);
    if (Args.empty() || Args[0] == L"help" || Args[0] == L"--help" || Args[0] == L"-h") {
        PrintHelp();
        return Args.empty() ? ExitUsage : ExitOk;
    }
    Result<CommandLine> Line = ParseArguments(Args);
    if (!Line) {
        PrintError(Line.error().Message + " (try: drift-meter help)");
        return ExitUsage;
    }
    if (Line->Command == L"capture") {
        return RunCapture(*Line);
    }
    if (Line->Command == L"wav") {
        return RunWav(*Line);
    }
    PrintError("unknown command " + Narrow(Line->Command) + " (try: drift-meter help)");
    return ExitUsage;
}
