#include "engine/Public/Net/NetworkMonitor.h"

#include <windows.h>
#include <netlistmgr.h>
#include <wrl/client.h>

#include <condition_variable>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

bool NetworkMonitor::QueryOnline() {
    // Called on worker threads: make sure COM is initialised (MTA) for this thread.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<INetworkListManager> Manager;
    if (FAILED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&Manager)))) {
        return true; // can't tell: assume online and let requests decide
    }
    NLM_CONNECTIVITY Connectivity = NLM_CONNECTIVITY_DISCONNECTED;
    if (FAILED(Manager->GetConnectivity(&Connectivity))) {
        return true;
    }
    return (Connectivity & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
}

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
            Update(QueryOnline());
        }
    });
}

NetworkMonitor::~NetworkMonitor() {
    Poller.request_stop();
}

void NetworkMonitor::SetChangeCallback(ChangeCallback Callback) {
    std::scoped_lock Lock(CallbackMutex);
    OnChange = std::move(Callback);
}

void NetworkMonitor::ReportNetworkFailure() {
    bForceCheck.store(true);
}

void NetworkMonitor::Update(const bool bNow) {
    if (bOnline.exchange(bNow) == bNow) {
        return;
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
}

} // namespace unsignedhx
