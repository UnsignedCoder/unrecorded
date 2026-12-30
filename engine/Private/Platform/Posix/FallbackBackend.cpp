#include "engine/Public/Playback/FallbackBackend.h"

// POSIX half of FallbackBackend (ADR-0251). STUB: the Android fallback player is a WebView in
// LoginActivity's process (ADR-0252, 14.2). Start fails, so the engine never selects it; every
// other call is inert.

namespace unsignedhx {

struct FallbackBackend::Impl {};

FallbackBackend::FallbackBackend(FallbackOptions) : Pimpl(std::make_unique<Impl>()) {}
FallbackBackend::~FallbackBackend() = default;

Result<void> FallbackBackend::Start() { return MakeError(ErrorCode::NeedsFallback, "the fallback player is not available on this platform yet"); }
Result<void> FallbackBackend::Load(const std::string&) { return MakeError(ErrorCode::NeedsFallback, "the fallback player is not available on this platform yet"); }
void FallbackBackend::Play() {}
void FallbackBackend::Pause() {}
void FallbackBackend::Seek(std::chrono::milliseconds) {}
void FallbackBackend::Stop() {}
void FallbackBackend::SetVolume(float) {}
PlayerState FallbackBackend::GetState() const { return PlayerState::Idle; }
std::chrono::milliseconds FallbackBackend::GetPosition() const { return std::chrono::milliseconds{0}; }
std::chrono::milliseconds FallbackBackend::GetDuration() const { return std::chrono::milliseconds{0}; }
void FallbackBackend::SetStateCallback(StateCallback) {}
bool FallbackBackend::IsPlayingAd() const { return false; }

} // namespace unsignedhx
