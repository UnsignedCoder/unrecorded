#include "engine/Public/Net/NetworkMonitor.h"

// POSIX half of NetworkMonitor. There is no portable connectivity API: report online and let
// requests decide (the same answer Windows gives when the Network List Manager can't tell).
// Android never polls: the engine runs the monitor host-driven from IAndroidHost's network
// callback (ADR-0251). A Linux port would probe netlink or NetworkManager here.

namespace unsignedhx {

bool NetworkMonitor::QueryOnline() {
    return true;
}

} // namespace unsignedhx
