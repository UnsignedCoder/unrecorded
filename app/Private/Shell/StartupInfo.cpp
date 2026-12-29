#include "app/Public/Shell/StartupInfo.h"

#include <QCoreApplication>
#include <QEvent>

#include <filesystem>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/Paths.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace unsignedhx {

StartupInfo::StartupInfo(QObject* Parent) : QObject(Parent), bStartHidden(bLaunchStartsHidden) {
#ifdef Q_OS_WIN
    BOOL bAnimations = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &bAnimations, 0)) {
        bReduceMotion = bAnimations == FALSE;
    }
#endif
    // Empty in QML tests that never call Paths::Initialise: a cold start then.
    if (!Paths::GetDataDir().empty()) {
        std::error_code Ec;
        bWarmStart = std::filesystem::exists(Paths::GetDataDir() / "metadata.json", Ec);
    }
}

StartupInfo::~StartupInfo() {
    SetWatching(false);
}

void StartupInfo::SetWatching(const bool bOn) {
    if (bOn == bWatching || !QCoreApplication::instance()) {
        return;
    }
    bWatching = bOn;
    if (bOn) {
        QCoreApplication::instance()->installEventFilter(this);
    } else {
        QCoreApplication::instance()->removeEventFilter(this);
    }
    emit watchingChanged();
}

bool StartupInfo::eventFilter(QObject* Watched, QEvent* Event) {
    if (bWatching) {
        switch (Event->type()) {
            case QEvent::KeyPress:
            case QEvent::MouseButtonPress:
            case QEvent::TouchBegin:
                // Seen once, then unhook: the event continues to its target untouched.
                SetWatching(false);
                emit userInput();
                break;
            default:
                break;
        }
    }
    return QObject::eventFilter(Watched, Event);
}

void StartupInfo::SetEngineReady() {
    if (bEngineReady) {
        return;
    }
    bEngineReady = true;
    emit engineReadyChanged();
}

long long StartupInfo::MsSinceProcessStart() {
#ifdef Q_OS_WIN
    FILETIME Created{}, Exited{}, Kernel{}, User{}, Now{};
    if (!GetProcessTimes(GetCurrentProcess(), &Created, &Exited, &Kernel, &User)) {
        return 0;
    }
    GetSystemTimePreciseAsFileTime(&Now);
    const auto Ticks = [](const FILETIME& T) { return (static_cast<unsigned long long>(T.dwHighDateTime) << 32) | T.dwLowDateTime; };
    // Wall clock, so a clock step back since launch can put Now before Created: the unsigned
    // difference would wrap to ~58,000 years. Report 0 then instead.
    const unsigned long long NowTicks = Ticks(Now);
    const unsigned long long CreatedTicks = Ticks(Created);
    if (NowTicks < CreatedTicks) {
        return 0;
    }
    return static_cast<long long>((NowTicks - CreatedTicks) / 10'000);
#else
    return 0;
#endif
}

void StartupInfo::markShellReady() {
    if (bShellReported) {
        return;
    }
    bShellReported = true;
    // 9.7.1 / ADR-0210: the first frame is the window with the startup animation; this is when the
    // first page (the cached Home) is complete under it. docs/PERFORMANCE.md reads both lines.
    YTM_LOG(LogUI, Info, "Shell ready {} ms after process start", MsSinceProcessStart());
    emit shellReady();
}

void StartupInfo::report(const int Frames, const double ElapsedMs, const double WorstFrameMs, const bool bSkipped) const {
    const double Fps = ElapsedMs > 0.0 ? Frames * 1000.0 / ElapsedMs : 0.0;
    YTM_LOG(LogUI, Info, "Startup animation: {} frames in {:.0f} ms ({:.1f} fps, worst frame {:.1f} ms){}{}", Frames, ElapsedMs, Fps, WorstFrameMs,
            bWarmStart ? ", warm start" : ", cold start", bSkipped ? ", skipped" : "");
}

} // namespace unsignedhx
