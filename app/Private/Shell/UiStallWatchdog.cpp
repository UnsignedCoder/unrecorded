#include "app/Public/Shell/UiStallWatchdog.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <string>
#include <vector>

#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    long long NowTicks() {
        return std::chrono::steady_clock::now().time_since_epoch().count();
    }

    /** One line (the logger escapes newlines): innermost frame first, " <- " between. */
    std::string JoinFrames(const std::string& Stack) {
        std::string Frames;
        std::size_t Start = 0;
        while (Start < Stack.size()) {
            std::size_t End = Stack.find('\n', Start);
            if (End == std::string::npos) {
                End = Stack.size();
            }
            std::string Frame = Stack.substr(Start, End - Start);
            Frame.erase(0, Frame.find_first_not_of(' '));
            if (!Frame.empty()) {
                Frames += (Frames.empty() ? "" : " <- ") + Frame;
            }
            Start = End + 1;
        }
        return Frames;
    }
} // namespace

UiStallWatchdog::UiStallWatchdog(const std::chrono::milliseconds InStallThreshold, QObject* Parent)
    : QObject(Parent), StallThreshold(InStallThreshold) {
#ifdef Q_OS_WIN
    GuiThreadId = GetCurrentThreadId();
#endif
    Heartbeat.store(NowTicks());
    Ticker.setInterval(50);
    Ticker.setTimerType(Qt::CoarseTimer);
    connect(&Ticker, &QTimer::timeout, this, [this] { Heartbeat.store(NowTicks()); });
    Ticker.start();
    Watcher = std::jthread([this](const std::stop_token Token) { Watch(Token); });
}

UiStallWatchdog::~UiStallWatchdog() {
    Watcher.request_stop();
    if (Watcher.joinable()) {
        Watcher.join();
    }
}

void UiStallWatchdog::Watch(const std::stop_token Token) {
    using namespace std::chrono;
    bool bInStall = false;
    std::vector<std::string> Samples;
    bool bReportedOngoing = false;
    long long StallStartTicks = 0;
    steady_clock::time_point NextSample;
    while (!Token.stop_requested()) {
        std::this_thread::sleep_for(milliseconds{50});
        const long long Last = Heartbeat.load();
        const auto Age = duration_cast<milliseconds>(steady_clock::duration(NowTicks() - Last));
        if (!bInStall && Age > StallThreshold) {
            bInStall = true;
            StallStartTicks = Last;
            Samples.clear();
            bReportedOngoing = false;
            NextSample = steady_clock::now();
        }
        if (bInStall && Last == StallStartTicks) {
            // Still stuck: sample again every SampleInterval, so a long stall shows where the
            // time goes, not only where the thread happened to be at the threshold.
            if (steady_clock::now() >= NextSample && Samples.size() < MaxSamples) {
#ifdef Q_OS_WIN
                Samples.push_back(CrashReporter::CaptureThreadStack(GuiThreadId, 64)); // QML stacks are deep: our frames sit far out
#endif
                NextSample = steady_clock::now() + SampleInterval;
            }
            // A thread that never recovers would never be reported: say so while it is still stuck.
            if (!bReportedOngoing && Age > HangThreshold && !Samples.empty()) {
                bReportedOngoing = true;
                YTM_LOG(LogUI, Error, "UI thread stuck for {} ms so far in: {}", Age.count(), JoinFrames(Samples.back()));
            }
        } else if (bInStall) {
            // Recovered: the stall lasted from the last heartbeat before it to the first after.
            const auto Length = duration_cast<milliseconds>(steady_clock::duration(Last - StallStartTicks));
            bInStall = false;
            ++StallCount;
            YTM_LOG(LogUI, Warning, "UI thread stalled for {} ms in: {}", Length.count(), Samples.empty() ? std::string("?") : JoinFrames(Samples.front()));
            for (std::size_t I = 1; I < Samples.size(); ++I) {
                YTM_LOG(LogUI, Info, "UI stall sample {} (+{} ms): {}", I + 1, static_cast<long long>(I) * SampleInterval.count(), JoinFrames(Samples[I]));
            }
#ifdef Q_OS_WIN
            CrashReporter::ReleaseSymbols(); // the report is written; don't keep DbgHelp's tables (9.7.2)
#endif
        }
    }
}

} // namespace unsignedhx
