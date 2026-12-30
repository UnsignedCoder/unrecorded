// POSIX half of SystemProxy (ADR-0251). Native code on Android can't read the system proxy, so
// the engine passes the host's ConnectivityManager.getDefaultProxy() (IAndroidHost::DefaultProxy)
// to SystemProxy::SetHost at start and after every network change. With no host (Linux tools),
// transfers go direct.

#include "engine/Public/Net/SystemProxy.h"

namespace unsignedhx::SystemProxy {

Setting Current() {
    return Detail::HostSetting();
}

} // namespace unsignedhx::SystemProxy
