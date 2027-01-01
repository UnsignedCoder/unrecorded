#include "engine/Public/Playback/FallbackBackend.h"

#include "engine/Public/Playback/FallbackView.h"

#include <utility>

// Android half of FallbackBackend (ADR-0258, ADR-0349): YouTube's own player in the app's
// foreground WebView (FallbackPlayer.kt, attached to MainActivity), reached through
// FallbackViewHost. All logic is the portable WebViewFallbackDriver; this file only forwards.
// Foreground only: Start fails and Play is refused while the app is in the background.

namespace unsignedhx {

struct FallbackBackend::Impl {
    WebViewFallbackDriver Driver{FallbackViewHost::Get()};
};

FallbackBackend::FallbackBackend(FallbackOptions) : Pimpl(std::make_unique<Impl>()) {}
FallbackBackend::~FallbackBackend() = default;

Result<void> FallbackBackend::Start() { return Pimpl->Driver.Start(); }
Result<void> FallbackBackend::Load(const std::string& VideoId) { return Pimpl->Driver.Load(VideoId); }
void FallbackBackend::Play() { Pimpl->Driver.Play(); }
void FallbackBackend::Pause() { Pimpl->Driver.Pause(); }
void FallbackBackend::Seek(const std::chrono::milliseconds Position) { Pimpl->Driver.Seek(Position); }
void FallbackBackend::Stop() { Pimpl->Driver.Stop(); }
void FallbackBackend::SetVolume(const float Linear) { Pimpl->Driver.SetVolume(Linear); }
PlayerState FallbackBackend::GetState() const { return Pimpl->Driver.GetState(); }
std::chrono::milliseconds FallbackBackend::GetPosition() const { return Pimpl->Driver.GetPosition(); }
std::chrono::milliseconds FallbackBackend::GetDuration() const { return Pimpl->Driver.GetDuration(); }
void FallbackBackend::SetStateCallback(StateCallback Callback) { Pimpl->Driver.SetStateCallback(std::move(Callback)); }
bool FallbackBackend::IsPlayingAd() const { return Pimpl->Driver.IsPlayingAd(); }

} // namespace unsignedhx
