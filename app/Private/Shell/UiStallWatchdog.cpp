#include "app/Public/Shell/UiStallWatchdog.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <string>

#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    long long NowTicks() {
        return std::chrono::steady_clock::now().time_since_epoch().count();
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
    std::string Stack;
    long long StallStartTicks = 0;
    while (!Token.stop_requested()) {
        std::this_thread::sleep_for(milliseconds{50});
        const long long Last = Heartbeat.load();
        const auto Age = duration_cast<milliseconds>(steady_clock::duration(NowTicks() - Last));
        if (!bInStall && Age > StallThreshold) {
            bInStall = true;
            StallStartTicks = Last;
#ifdef Q_OS_WIN
            Stack = CrashReporter::CaptureThreadStack(GuiThreadId);
#endif
        } else if (bInStall && Last != StallStartTicks) {
            // Recovered: the stall lasted from the last heartbeat before it to the first after.
            const auto Length = duration_cast<milliseconds>(steady_clock::duration(Last - StallStartTicks));
            bInStall = false;
            ++StallCount;
            // One line (the logger escapes newlines): innermost frame first, " <- " between.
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
            YTM_LOG(LogUI, Warning, "UI thread stalled for {} ms in: {}", Length.count(), Frames);
        }
    }
}

} // namespace unsignedhx
