#include "app/Public/Visualizer/AudioVisualizer.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"

namespace unsignedhx {

namespace {
    /** Reads closer together than this share one FFT (two visualizers in the same frame). */
    constexpr qint64 SharedFrameMs = 4;
    /** Levels below this count as silent for `settled`. */
    constexpr float RestLevel = 0.004f;
    /** `time` wraps here (a whole number of 2π cycles, so periodic motion doesn't jump). */
    constexpr double TimeWrap = 2.0 * std::numbers::pi * 1000.0;

    /** One-pole coefficient. */
    double Ease(const double DeltaSeconds, const double TauSeconds) {
        return 1.0 - std::exp(-DeltaSeconds / TauSeconds);
    }

    /** What every engine-backed visualizer shares (GUI thread only). */
    struct SharedEngineState {
        Engine* For = nullptr;
        int ActiveCount = 0;
        AudioSpectrum Last;
        bool bLastLive = false;
        QElapsedTimer Since;
    };

    /** SetBackendFactoryForTests (GUI thread only). */
    std::function<VisualizerBackend()>& TestFactory() {
        static std::function<VisualizerBackend()> Factory;
        return Factory;
    }
} // namespace

VisualizerBackend MakeEngineVisualizerBackend(Engine* InEngine) {
    if (!InEngine) {
        return {};
    }
    static SharedEngineState Shared;
    if (Shared.For != InEngine) {
        Shared = SharedEngineState{};
        Shared.For = InEngine;
    }
    VisualizerBackend Backend;
    Backend.SetEnabled = [InEngine](const bool bEnabled) {
        if (Shared.For != InEngine) {
            return;
        }
        const int Before = Shared.ActiveCount;
        Shared.ActiveCount = std::max(0, Shared.ActiveCount + (bEnabled ? 1 : -1));
        if ((Before == 0) != (Shared.ActiveCount == 0)) {
            InEngine->SetAudioSpectrumEnabled(Shared.ActiveCount > 0);
        }
    };
    Backend.Read = [InEngine](AudioSpectrum& Out) {
        if (Shared.For != InEngine) {
            return false;
        }
        if (Shared.Since.isValid() && Shared.Since.elapsed() < SharedFrameMs) {
            Out = Shared.Last;
            return Shared.bLastLive;
        }
        Shared.bLastLive = InEngine->GetAudioSpectrum(Shared.Last);
        Shared.Since.start();
        Out = Shared.Last;
        return Shared.bLastLive;
    };
    return Backend;
}

AudioVisualizer::AudioVisualizer(QObject* Parent)
    : AudioVisualizer(TestFactory() ? TestFactory()() : MakeEngineVisualizerBackend(AppContext::GetEngine()), Parent) {}

void AudioVisualizer::SetBackendFactoryForTests(std::function<VisualizerBackend()> Factory) {
    TestFactory() = std::move(Factory);
}

AudioVisualizer::AudioVisualizer(VisualizerBackend InBackend, QObject* Parent) : QObject(Parent), Backend(std::move(InBackend)) {}

AudioVisualizer::~AudioVisualizer() {
    if (bActive && Backend.SetEnabled) {
        Backend.SetEnabled(false);
    }
}

QVector4D AudioVisualizer::Band(const int Index) const {
    const std::size_t Base = static_cast<std::size_t>(Index) * 4;
    return {Levels.Bands[Base], Levels.Bands[Base + 1], Levels.Bands[Base + 2], Levels.Bands[Base + 3]};
}

void AudioVisualizer::SetActive(const bool bValue) {
    if (bActive == bValue) {
        return;
    }
    bActive = bValue;
    if (Backend.SetEnabled) {
        Backend.SetEnabled(bActive);
    }
    Clock.invalidate(); // the first tick after a pause must not see the whole pause as one frame
    emit activeChanged();
}

void AudioVisualizer::SetPlaying(const bool bValue) {
    if (bPlaying == bValue) {
        return;
    }
    bPlaying = bValue;
    emit playingChanged();
    UpdateSettled();
}

void AudioVisualizer::tick() {
    if (!bActive) {
        return;
    }
    double Delta = 1.0 / 60.0;
    if (Clock.isValid()) {
        Delta = std::clamp(static_cast<double>(Clock.nsecsElapsed()) / 1e9, 1.0 / 480.0, 0.1);
    }
    Clock.start();

    AudioSpectrum Next;
    if (Backend.Read) {
        Backend.Read(Next);
    }
    const bool bLiveChanged = Next.bLive != Levels.bLive || Next.bPcmAvailable != Levels.bPcmAvailable;
    Levels = Next;

    // Idle blend: quick into live audio, slower out of it (a pause shouldn't snap to the idle look).
    const double IdleTarget = Levels.bLive ? 0.0 : 1.0;
    Idle += (IdleTarget - Idle) * Ease(Delta, Levels.bLive ? 0.3 : 0.8);
    // Motion speed follows the music; the synthetic idle motion keeps a gentle pace; paused = still.
    const double SpeedTarget = !bPlaying ? 0.0 : Levels.bLive ? 0.35 + 1.4 * Levels.Rms : 0.45;
    Speed += (SpeedTarget - Speed) * Ease(Delta, 0.6);
    Time = std::fmod(Time + Speed * Delta, TimeWrap);

    emit levelsChanged();
    if (bLiveChanged) {
        emit liveChanged();
    }
    UpdateSettled();
}

void AudioVisualizer::UpdateSettled() {
    const float Loudest = *std::max_element(Levels.Bands.begin(), Levels.Bands.end());
    const bool bRest = !bPlaying && Speed < 0.005 && Loudest < RestLevel && Levels.Rms < RestLevel && Levels.Beat < RestLevel;
    if (bRest != bSettled) {
        bSettled = bRest;
        emit settledChanged();
    }
}

} // namespace unsignedhx
