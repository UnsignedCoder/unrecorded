#include "engine/Public/Jam/JamTransport.h"

// POSIX half of CreateJamTransport (ADR-0251). STUB until the Jam port: Android will use curl's
// WebSocket API with the served leaf certificate from CURLINFO_CERTINFO (PLATFORM_ANDROID.md
// "Network, TLS and proxies"). Every call fails with a clear error; nothing connects.

namespace unsignedhx {

namespace {
    class UnavailableJamTransport final : public IJamTransport {
    public:
        Result<JamHttpResponse> Request(std::string_view, const std::string&, const std::string&, std::chrono::milliseconds) override {
            return MakeError(ErrorCode::NetworkUnavailable, "Jam is not available on this platform yet");
        }
        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string&, std::chrono::milliseconds) override {
            return MakeError(ErrorCode::NetworkUnavailable, "Jam is not available on this platform yet");
        }
    };
} // namespace

std::unique_ptr<IJamTransport> CreateJamTransport() { return std::make_unique<UnavailableJamTransport>(); }

} // namespace unsignedhx
