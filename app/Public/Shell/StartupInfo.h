#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>

namespace unsignedhx {

    /**
     * @brief What the startup animation (9.11.3) needs from outside QML: the Windows
     *        "Animation effects" setting, whether this is a warm start, and a way to notice
     *        any key or click without taking it away from the UI.
     *
     * QML singleton `Startup`. The animation is an overlay that never takes focus and accepts
     * no mouse events, so the window under it is usable from the first frame. When `watching`
     * is true an application-wide event filter emits userInput() on the first key press or
     * mouse press, and lets the event through untouched.
     *
     * @note `reduceMotion` is read once (SPI_GETCLIENTAREAANIMATION): the animation is over long
     *       before anyone could change it. A warm start means the library snapshot
     *       (`<Data>/metadata.json`) exists, so the warm-start load has real work in parallel.
     * @see app/qml/shell/StartupSplash.qml, ADR-0085
     */
    class StartupInfo : public QObject { // not final: QML's element wrapper derives from it
        Q_OBJECT
        QML_NAMED_ELEMENT(Startup)
        QML_SINGLETON
        /** True when Windows "Animation effects" is off: the animation is skipped (instant). */
        Q_PROPERTY(bool reduceMotion READ IsReduceMotion CONSTANT)
        /** True when a library snapshot exists (not the first run): the animation is shortened. */
        Q_PROPERTY(bool warmStart READ IsWarmStart CONSTANT)
        /** While true, the first key or mouse press anywhere in the app emits userInput(). */
        Q_PROPERTY(bool watching READ IsWatching WRITE SetWatching NOTIFY watchingChanged)

    public:
        /** @brief Reads the system setting and the warm-start marker. */
        explicit StartupInfo(QObject* Parent = nullptr);
        /** @brief Removes the event filter if it is still installed. */
        ~StartupInfo() override;

        /** @brief See the `reduceMotion` property. */
        bool IsReduceMotion() const { return bReduceMotion; }
        /** @brief See the `warmStart` property. */
        bool IsWarmStart() const { return bWarmStart; }
        /** @brief See the `watching` property. */
        bool IsWatching() const { return bWatching; }
        /** @brief Installs or removes the application-wide input watcher. */
        void SetWatching(bool bOn);

        /**
         * @brief Logs how the animation ran (PERFORMANCE.md numbers come from this line).
         * @param Frames Frames rendered while it played.
         * @param ElapsedMs Wall time it played.
         * @param WorstFrameMs The longest frame interval seen.
         * @param bSkipped True if the user skipped it.
         */
        Q_INVOKABLE void report(int Frames, double ElapsedMs, double WorstFrameMs, bool bSkipped) const;

    signals:
        /** @brief The first key or mouse press while watching (the event itself is not consumed). */
        void userInput();
        /** @brief `watching` changed. */
        void watchingChanged();

    protected:
        /** @brief Watches for key and mouse presses; never filters anything out. */
        bool eventFilter(QObject* Watched, QEvent* Event) override;

    private:
        /** Windows "Animation effects" is off. */
        bool bReduceMotion = false;
        /** A library snapshot exists at startup. */
        bool bWarmStart = false;
        /** The event filter is installed. */
        bool bWatching = false;
    };

} // namespace unsignedhx
