#include "engine/Public/Stream/JsSandbox.h"

// POSIX half of JsSandbox (ADR-0251). STUB for a desktop POSIX port: Android has its own half,
// Platform/Android/JsSandbox.cpp (the isolated `:jsbox` service, ADR-0255). Every call fails
// closed; no JavaScript runs in the engine's process.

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
    NextId = 0;
    return {};
}
void JsSandbox::SetPlatformHost(std::shared_ptr<IAndroidHost>) {}
void JsSandbox::SetIdleTimeout(std::chrono::milliseconds) {}
Result<std::uint32_t> JsSandbox::GetChildIntegrityRid() { return std::unexpected(NotYet()); }
Result<bool> JsSandbox::IsChildInJob() { return std::unexpected(NotYet()); }
Result<JsSandbox::Isolation> JsSandbox::Inspect() { return std::unexpected(NotYet()); }
Result<void> JsSandbox::StallForTest(std::chrono::milliseconds, std::chrono::milliseconds) { return std::unexpected(NotYet()); }
std::filesystem::path JsSandbox::DefaultExePath() { return {}; }
Result<std::string> JsSandbox::Roundtrip(const std::string&, std::chrono::milliseconds) { return std::unexpected(NotYet()); }
Result<void> JsSandbox::EnsureStarted() { return std::unexpected(NotYet()); }
void JsSandbox::Kill() {}

} // namespace unsignedhx
