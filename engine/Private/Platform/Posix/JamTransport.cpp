#include "engine/Public/Jam/JamTransport.h"

#include "engine/Public/Jam/CurlJamTransport.h"

// POSIX half of CreateJamTransport (ADR-0251, ADR-0275): the curl WebSocket transport
// (Private/Jam/CurlJamTransport.cpp). Trust is curl's default store until 14.1.3 hands the
// Android system roots in through CurlJamTransportOptions::CaBundlePem.

namespace unsignedhx {

std::unique_ptr<IJamTransport> CreateJamTransport() { return CreateCurlJamTransport({}); }

} // namespace unsignedhx
