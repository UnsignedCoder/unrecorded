#include "engine/Public/Net/NetworkMonitor.h"

#include <windows.h>
#include <netlistmgr.h>
#include <wrl/client.h>

// Windows half of NetworkMonitor: the Network List Manager probe. The poll loop is portable
// (Private/Net/NetworkMonitor.cpp).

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

} // namespace unsignedhx
