#include "engine/Public/Stream/JsSandbox.h"

// POSIX half of JsSandbox (ADR-0251). STUB until the jsbox port: Android runs the player
// JavaScript in the isolated `:jsbox` service through IAndroidHost::AttachJsBox and a socketpair
// (ADR-0255, PLATFORM_ANDROID.md "The JS sandbox"). Every call fails closed; no JavaScript runs
// in the engine's process.

namespace unsignedhx {

namespace {
    Error NotYet() { return Error{ErrorCode::InvalidState, "the JavaScript sandbox is not available on this platform yet"}; }
} // namespace

struct JsSandbox::Impl {};

JsSandbox::JsSandbox(std::filesystem::path InExePath) : ExePath(std::move(InExePath)) {}
JsSandbox::~JsSandbox() = default;

Result<void> JsSandbox::Load(const std::string&, std::chrono::milliseconds) { return std::unexpected(NotYet()); }
Result<std::string> JsSandbox::Call(const std::string&, const std::vector<std::string>&, std::chrono::milliseconds) { return std::unexpected(NotYet()); }
Result<void> JsSandbox::Reset() {
    NextId = 0; // the request counter the Android jsbox client will number its JSON lines with
    return {};
}
Result<std::uint32_t> JsSandbox::GetChildIntegrityRid() { return std::unexpected(NotYet()); }
Result<bool> JsSandbox::IsChildInJob() { return std::unexpected(NotYet()); }
Result<JsSandbox::Isolation> JsSandbox::Inspect() { return std::unexpected(NotYet()); }
std::filesystem::path JsSandbox::DefaultExePath() { return {}; }
Result<std::string> JsSandbox::Roundtrip(const std::string&, std::chrono::milliseconds) { return std::unexpected(NotYet()); }
Result<void> JsSandbox::EnsureStarted() { return std::unexpected(NotYet()); }
void JsSandbox::Kill() {}

} // namespace unsignedhx
