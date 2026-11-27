#pragma once
#include <functional>

#include <QElapsedTimer>
#include <QObject>
#include <QVector4D>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Audio/SpectrumAnalyzer.h"

namespace unsignedhx {
    class Engine;

    /**
     * @brief The seam between AudioVisualizer and whatever supplies the spectrum (tests pass fakes).
     *
     * @note GUI thread only. Both members may be empty (no engine: the visualizer idles).
     */
    struct VisualizerBackend {
        /** Turns the engine's audio tap on or off (reference-counted by the engine backend). */
        std::function<void(bool bEnabled)> SetEnabled;
        /** Reads this frame's levels; returns whether they came from fresh audio. */
        std::function<bool(AudioSpectrum& Out)> Read;
    };

    /**
     * @brief The backend the app uses: Engine::SetAudioSpectrumEnabled / GetAudioSpectrum.
     *
     * Every visualizer on screen (the window background and Now Playing's) shares one backend
     * state: the tap stays on while any of them is active, and reads within the same frame
     * (under 4 ms apart) reuse one FFT instead of running it per visualizer.
     * @param InEngine The engine, or null (an empty backend).
     */
    VisualizerBackend MakeEngineVisualizerBackend(Engine* InEngine);

    /**
     * @brief Per-frame visualizer levels for QML shaders (docs/ui/QT_UI.md "Visualizer background").
     *
     * The view drives it with one `tick()` per display frame from a FrameAnimation (the
     * LyricsModel pattern, ADR-0044). A tick reads the engine spectrum once and publishes it as
     * eight `vec4` band uniforms plus rms, peak and beat, with one `levelsChanged` signal, so a
     * frame costs one signal and one uniform upload.
     *
     * **Idle.** Without fresh audio (paused, nothing playing, the fallback player) `idle` eases
     * to 1 and the shaders blend in their own gentle synthetic motion. `time` advances with a
     * speed that follows the music's energy and eases to 0 when not `playing`; `settled` turns
     * true once everything has come to rest, so the view can stop ticking (no frames while idle).
     *
     * **Cost control.** The engine tap is enabled only while `active` (the view sets it from
     * "setting on, window visible and not minimised, motion on"). Inactive, tick() does nothing.
     *
     * @note GUI thread only.
     */
    class AudioVisualizer : public QObject {
        Q_OBJECT
        QML_ELEMENT
        /** Tap on and ticking allowed (the visualizer is on screen). */
        Q_PROPERTY(bool active READ IsActive WRITE SetActive NOTIFY activeChanged)
        /** Music is playing (bind to PlayerBridge.playing): time keeps moving, idle motion runs. */
        Q_PROPERTY(bool playing READ IsPlaying WRITE SetPlaying NOTIFY playingChanged)
        /** Bands 0..31, four per vector (shader uniforms b0..b7). */
        Q_PROPERTY(QVector4D band0 READ GetBand0 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band1 READ GetBand1 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band2 READ GetBand2 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band3 READ GetBand3 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band4 READ GetBand4 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band5 READ GetBand5 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band6 READ GetBand6 NOTIFY levelsChanged)
        Q_PROPERTY(QVector4D band7 READ GetBand7 NOTIFY levelsChanged)
        /** Loudness 0..1 (smoothed RMS). */
        Q_PROPERTY(qreal rms READ GetRms NOTIFY levelsChanged)
        /** Peak 0..1. */
        Q_PROPERTY(qreal peak READ GetPeak NOTIFY levelsChanged)
        /** Beat pulse 0..1. */
        Q_PROPERTY(qreal beat READ GetBeat NOTIFY levelsChanged)
        /** 0 = live audio, 1 = synthetic idle motion; eases between them. */
        Q_PROPERTY(qreal idle READ GetIdle NOTIFY levelsChanged)
        /** Animation phase in seconds (speed follows the music; stops when not playing). */
        Q_PROPERTY(qreal time READ GetTime NOTIFY levelsChanged)
        /** True while the levels come from fresh audio. */
        Q_PROPERTY(bool live READ IsLive NOTIFY liveChanged)
        /** False on the fallback player, which gives the engine no PCM (Settings explains it). */
        Q_PROPERTY(bool pcmAvailable READ IsPcmAvailable NOTIFY liveChanged)
        /** Everything is at rest (not playing, levels and motion at 0): the view may stop ticking. */
        Q_PROPERTY(bool settled READ IsSettled NOTIFY settledChanged)

    public:
        /** @brief Uses the Engine from AppContext (MakeEngineVisualizerBackend). */
        explicit AudioVisualizer(QObject* Parent = nullptr);
        /** @brief With an explicit backend (tests). */
        AudioVisualizer(VisualizerBackend InBackend, QObject* Parent = nullptr);
        ~AudioVisualizer() override;

        /**
         * @brief Replaces the backend that QML-created visualizers get (tests and the frame-timing
         *        run feed synthetic audio). Empty = the engine again.
         */
        static void SetBackendFactoryForTests(std::function<VisualizerBackend()> Factory);

        /** @brief One display frame: read the spectrum, ease idle and time, emit levelsChanged once. */
        Q_INVOKABLE void tick();

        bool IsActive() const { return bActive; }
        void SetActive(bool bValue);
        bool IsPlaying() const { return bPlaying; }
        void SetPlaying(bool bValue);
        QVector4D GetBand0() const { return Band(0); }
        QVector4D GetBand1() const { return Band(1); }
        QVector4D GetBand2() const { return Band(2); }
        QVector4D GetBand3() const { return Band(3); }
        QVector4D GetBand4() const { return Band(4); }
        QVector4D GetBand5() const { return Band(5); }
        QVector4D GetBand6() const { return Band(6); }
        QVector4D GetBand7() const { return Band(7); }
        qreal GetRms() const { return Levels.Rms; }
        qreal GetPeak() const { return Levels.Peak; }
        qreal GetBeat() const { return Levels.Beat; }
        qreal GetIdle() const { return Idle; }
        qreal GetTime() const { return Time; }
        bool IsLive() const { return Levels.bLive; }
        bool IsPcmAvailable() const { return Levels.bPcmAvailable; }
        bool IsSettled() const { return bSettled; }

    signals:
        void activeChanged();
        void playingChanged();
        void levelsChanged();
        void liveChanged();
        void settledChanged();

    private:
        /** Bands 4·Index .. 4·Index+3. */
        QVector4D Band(int Index) const;
        void UpdateSettled();

        VisualizerBackend Backend;
        AudioSpectrum Levels;
        /** Frame interval clock. */
        QElapsedTimer Clock;
        bool bActive = false;
        bool bPlaying = false;
        bool bSettled = true;
        /** Idle blend 0..1 (starts idle). */
        double Idle = 1.0;
        /** Animation phase and its current speed. */
        double Time = 0.0;
        double Speed = 0.0;
    };
} // namespace unsignedhx
