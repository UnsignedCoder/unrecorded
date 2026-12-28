#pragma once
#include <QBasicTimer>
#include <QObject>
#include <QPointer>
#include <QQmlIncubationController>

class QQuickWindow;

namespace unsignedhx {

    /**
     * @brief Incubates QML objects during startup in slices of SliceMs between frames, then hands
     *        incubation back to the window's own controller (ADR-0210).
     *
     * The shell (AppShell.qml) is created asynchronously while the startup animation plays. Qt's
     * window controller gives an incubation a third of a frame while an animation runs (about
     * 5 ms at 60 Hz), which would stretch the shell's creation over several seconds; a synchronous
     * creation would freeze the animation. This controller runs SliceMs of incubation from a
     * zero-length timer, returns to the event loop (frames, input) and goes on, so the shell is
     * built at roughly two thirds of the GUI thread while the animation keeps most of its frames
     * (docs/PERFORMANCE.md measured 45-53 fps at 60 Hz during incubation).
     *
     * HandOver() installs the window's controller as the engine's (the behaviour every page
     * build had before, ADR-0039) as soon as nothing is incubating.
     *
     * @note GUI thread only. Install it with QQmlEngine::setIncubationController before the first
     *       window is created, or the window installs its own.
     */
    class StartupIncubation final : public QObject, public QQmlIncubationController {
        Q_OBJECT

    public:
        /** Incubation per slice (ms). */
        static constexpr int DefaultSliceMs = 10;

        /** @param InSliceMs Incubation time per slice, in ms (at least 1). */
        explicit StartupIncubation(int InSliceMs = DefaultSliceMs, QObject* Parent = nullptr);

        /**
         * @brief Gives incubation back to Window's controller once nothing is incubating (at once
         *        if nothing is). Does nothing if this controller isn't the engine's.
         * @param Window The window whose incubationController() takes over (null: none, Qt's default).
         */
        void HandOver(QQuickWindow* Window);
        /** @brief True once HandOver has installed the window's controller. */
        bool IsHandedOver() const { return bHandedOver; }
        /** @brief Slices run so far (tests, the startup log). */
        int GetSlices() const { return Slices; }

    protected:
        /** @brief Starts slicing when objects begin incubating; hands over when they are done. */
        void incubatingObjectCountChanged(int Count) override;
        /** @brief One slice. */
        void timerEvent(QTimerEvent* Event) override;

    private:
        /** Installs the window's controller now (nothing is incubating). */
        void FinishHandOver();

        /** Incubation per slice (ms). */
        int SliceMs;
        /** Zero-length timer driving the slices. */
        QBasicTimer Ticker;
        /** The window to hand over to, once HandOver was asked for. */
        QPointer<QQuickWindow> HandOverTo;
        /** HandOver was asked for. */
        bool bHandOverPending = false;
        /** The window's controller is installed. */
        bool bHandedOver = false;
        /** Slices run. */
        int Slices = 0;
    };

} // namespace unsignedhx
