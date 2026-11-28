#include "app/Public/Shell/StartupIncubation.h"

#include <algorithm>

#include <QQmlEngine>
#include <QQuickWindow>
#include <QTimerEvent>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

StartupIncubation::StartupIncubation(const int InSliceMs, QObject* Parent) : QObject(Parent), SliceMs(std::max(1, InSliceMs)) {}

void StartupIncubation::incubatingObjectCountChanged(const int Count) {
    if (Count > 0) {
        if (!Ticker.isActive()) {
            Ticker.start(0, this);
        }
        return;
    }
    Ticker.stop();
    if (bHandOverPending) {
        // Not from inside the engine's own bookkeeping: switch controllers on the next turn.
        QMetaObject::invokeMethod(this, [this] { FinishHandOver(); }, Qt::QueuedConnection);
    }
}

void StartupIncubation::timerEvent(QTimerEvent* Event) {
    if (Event->timerId() != Ticker.timerId()) {
        QObject::timerEvent(Event);
        return;
    }
    if (incubatingObjectCount() == 0) {
        Ticker.stop();
        return;
    }
    ++Slices;
    incubateFor(SliceMs);
    if (incubatingObjectCount() == 0) {
        Ticker.stop();
    }
}

void StartupIncubation::HandOver(QQuickWindow* Window) {
    if (bHandedOver || bHandOverPending) {
        return;
    }
    HandOverTo = Window;
    bHandOverPending = true;
    if (incubatingObjectCount() == 0) {
        FinishHandOver();
    }
}

void StartupIncubation::FinishHandOver() {
    if (bHandedOver || !bHandOverPending) {
        return;
    }
    QQmlEngine* Qml = engine();
    if (!Qml || Qml->incubationController() != this) {
        bHandOverPending = false;
        return; // someone else's controller is installed: nothing to hand over
    }
    if (incubatingObjectCount() > 0) {
        return; // something started incubating meanwhile: incubatingObjectCountChanged(0) comes back here
    }
    Ticker.stop();
    bHandOverPending = false;
    bHandedOver = true;
    QQmlIncubationController* WindowController = HandOverTo ? HandOverTo->incubationController() : nullptr;
    Qml->setIncubationController(WindowController);
    YTM_LOG(LogUI, Debug, "Startup incubation handed over after {} slices", Slices);
}

} // namespace unsignedhx
