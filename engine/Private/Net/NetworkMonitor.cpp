#include "engine/Public/Net/NetworkMonitor.h"

#include <condition_variable>

#include "engine/Public/Core/LogCategories.h"

// The portable half: the poll loop and the change bookkeeping. QueryOnline is per platform
// (Private/Platform/Win/NetworkMonitor.cpp, Private/Platform/Posix/NetworkMonitor.cpp).

namespace unsignedhx {

NetworkMonitor::NetworkMonitor(const std::chrono::milliseconds PollInterval) : Interval(PollInterval) {
    bOnline.store(QueryOnline());
    Poller = std::jthread([this](std::stop_token Token) {
        std::mutex M;
        std::condition_variable_any Cv;
        while (!Token.stop_requested()) {
            std::unique_lock Lock(M);
            Cv.wait_for(Lock, Token, Interval, [this] { return bForceCheck.load(); });
            if (Token.stop_requested()) {
                return;
            }
            bForceCheck.store(false);
            if (Update(QueryOnline())) {
                NotifyConditions();
            }
        }
    });
}

NetworkMonitor::NetworkMonitor(HostDriven, const bool bInitiallyOnline) : bHostDriven(true) {
    bOnline.store(bInitiallyOnline);
}

NetworkMonitor::~NetworkMonitor() {
    Poller.request_stop();
}

void NetworkMonitor::SetChangeCallback(ChangeCallback Callback) {
    std::scoped_lock Lock(CallbackMutex);
    OnChange = std::move(Callback);
}

void NetworkMonitor::SetConditionsCallback(ConditionsCallback Callback) {
    std::scoped_lock Lock(CallbackMutex);
    OnConditions = std::move(Callback);
}

void NetworkMonitor::ReportNetworkFailure() {
    bForceCheck.store(true);
}

void NetworkMonitor::SetOnline(const bool bNow) {
    if (Update(bNow)) {
        NotifyConditions();
    }
}

void NetworkMonitor::SetHostState(const bool bNowOnline, const bool bNowUnmetered, const bool bNowDataSaver) {
    const bool bWasUnmetered = bUnmetered.exchange(bNowUnmetered);
    const bool bWasDataSaver = bDataSaver.exchange(bNowDataSaver);
    const bool bKindChanged = bWasUnmetered != bNowUnmetered || bWasDataSaver != bNowDataSaver;
    if (bKindChanged) {
        YTM_LOG(LogNet, Info, "Network is {}{}", bNowUnmetered ? "unmetered" : "metered", bNowDataSaver ? ", Data Saver on" : "");
    }
    if (Update(bNowOnline) || bKindChanged) {
        NotifyConditions();
    }
}

NetworkKind NetworkMonitor::GetKind() const {
    if (!bOnline.load()) {
        return NetworkKind::Offline;
    }
    return bUnmetered.load() ? NetworkKind::Unmetered : NetworkKind::Metered;
}

bool NetworkMonitor::Update(const bool bNow) {
    if (bOnline.exchange(bNow) == bNow) {
        return false;
    }
    YTM_LOG(LogNet, Info, "Network is now {}", bNow ? "online" : "offline");
    ChangeCallback Callback;
    {
        std::scoped_lock Lock(CallbackMutex);
        Callback = OnChange;
    }
    if (Callback) {
        Callback(bNow);
    }
    return true;
}

void NetworkMonitor::NotifyConditions() {
    ConditionsCallback Callback;
    {
        std::scoped_lock Lock(CallbackMutex);
        Callback = OnConditions;
    }
    if (Callback) {
        Callback();
    }
}

} // namespace unsignedhx
