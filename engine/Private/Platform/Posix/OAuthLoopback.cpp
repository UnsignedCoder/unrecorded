#include "engine/Public/Migration/OAuthLoopback.h"

// POSIX half of OAuthLoopbackListener (ADR-0251). STUB: the Spotify migration is desktop-only
// (ADR-0262). The request parser is portable (Private/Migration/OAuthLoopbackParse.cpp).

namespace unsignedhx {

struct OAuthLoopbackListener::Impl {};

Result<std::unique_ptr<OAuthLoopbackListener>> OAuthLoopbackListener::Bind(const OAuthLoopbackOptions&) {
    return MakeError(ErrorCode::InvalidState, "the Spotify sign-in listener is desktop-only");
}
OAuthLoopbackListener::~OAuthLoopbackListener() = default;
std::uint16_t OAuthLoopbackListener::GetPort() const { return 0; }
std::string OAuthLoopbackListener::GetRedirectUri() const { return {}; }
Result<std::string> OAuthLoopbackListener::WaitForCode(const std::stop_token&) { return MakeError(ErrorCode::InvalidState, "the Spotify sign-in listener is desktop-only"); }

} // namespace unsignedhx
