#include "engine/Public/Jam/JamLink.h"

#include <algorithm>
#include <charconv>
#include <format>

namespace unsignedhx {

namespace {
    bool IsB64UrlChar(const char C) { return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' || C == '_'; }

    std::string Lower(std::string_view Text) {
        std::string Out(Text);
        std::transform(Out.begin(), Out.end(), Out.begin(), [](const char C) { return C >= 'A' && C <= 'Z' ? static_cast<char>(C - 'A' + 'a') : C; });
        return Out;
    }

    std::string_view Trim(std::string_view Text) {
        while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t' || Text.front() == '\r' || Text.front() == '\n')) {
            Text.remove_prefix(1);
        }
        while (!Text.empty() && (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r' || Text.back() == '\n')) {
            Text.remove_suffix(1);
        }
        return Text;
    }

    std::string Authority(const JamServerAddress& A) {
        const bool bDefault = (A.bSecure && A.Port == 443) || (!A.bSecure && A.Port == 80);
        return bDefault ? A.Host : std::format("{}:{}", A.Host, A.Port);
    }
} // namespace

std::string JamServerAddress::HttpUrl(const std::string_view Path) const {
    return std::format("{}://{}{}{}", bSecure ? "https" : "http", Authority(*this), BasePath, Path);
}

std::string JamServerAddress::WebSocketUrl(const std::string_view Path) const {
    return std::format("{}://{}{}{}", bSecure ? "wss" : "ws", Authority(*this), BasePath, Path);
}

bool JamServerAddress::IsLoopback() const { return Host == "localhost" || Host == "127.0.0.1" || Host == "[::1]"; }

namespace JamLink {

Result<JamServerAddress> ParseServerUrl(std::string_view Url) {
    Url = Trim(Url);
    if (Url.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "No Jam server is set. Add one in Settings.");
    }
    if (Url.size() > 512) {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server URL is too long.");
    }
    const std::size_t SchemeEnd = Url.find("://");
    if (SchemeEnd == std::string_view::npos) {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server URL must start with https:// or wss://.");
    }
    const std::string Scheme = Lower(Url.substr(0, SchemeEnd));
    JamServerAddress Out;
    if (Scheme == "https" || Scheme == "wss") {
        Out.bSecure = true;
        Out.Port = 443;
    } else if (Scheme == "http" || Scheme == "ws") {
        Out.bSecure = false;
        Out.Port = 80;
    } else {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server URL must start with https:// or wss://.");
    }
    std::string_view Rest = Url.substr(SchemeEnd + 3);
    if (Rest.find_first_of("?#@\\ ") != std::string_view::npos) {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server URL can't contain a user name, query or fragment.");
    }
    const std::size_t Slash = Rest.find('/');
    std::string_view HostPort = Rest.substr(0, Slash);
    std::string_view Path = Slash == std::string_view::npos ? std::string_view{} : Rest.substr(Slash);
    while (!Path.empty() && Path.back() == '/') {
        Path.remove_suffix(1);
    }
    for (const char C : Path) {
        if (!(IsB64UrlChar(C) || C == '/' || C == '.')) {
            return MakeError(ErrorCode::InvalidArgument, "The Jam server URL path has characters that aren't allowed.");
        }
    }
    if (Path.find("..") != std::string_view::npos) {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server URL path has characters that aren't allowed.");
    }
    std::string_view Host = HostPort;
    std::string_view PortText;
    if (!HostPort.empty() && HostPort.front() == '[') {
        const std::size_t Close = HostPort.find(']');
        if (Close == std::string_view::npos) {
            return MakeError(ErrorCode::InvalidArgument, "The Jam server address isn't valid.");
        }
        Host = HostPort.substr(0, Close + 1);
        const std::string_view After = HostPort.substr(Close + 1);
        if (!After.empty()) {
            if (After.front() != ':') {
                return MakeError(ErrorCode::InvalidArgument, "The Jam server address isn't valid.");
            }
            PortText = After.substr(1);
        }
        for (const char C : Host.substr(1, Host.size() - 2)) {
            if (!((C >= '0' && C <= '9') || (C >= 'a' && C <= 'f') || (C >= 'A' && C <= 'F') || C == ':')) {
                return MakeError(ErrorCode::InvalidArgument, "The Jam server address isn't valid.");
            }
        }
    } else {
        if (const std::size_t Colon = HostPort.find(':'); Colon != std::string_view::npos) {
            Host = HostPort.substr(0, Colon);
            PortText = HostPort.substr(Colon + 1);
        }
        for (const char C : Host) {
            if (!((C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '.' || C == '-')) {
                return MakeError(ErrorCode::InvalidArgument, "The Jam server address isn't valid.");
            }
        }
    }
    if (Host.empty() || Host.size() > 253) {
        return MakeError(ErrorCode::InvalidArgument, "The Jam server address isn't valid.");
    }
    if (!PortText.empty()) {
        unsigned Port = 0;
        const auto [End, Ec] = std::from_chars(PortText.data(), PortText.data() + PortText.size(), Port);
        if (Ec != std::errc{} || End != PortText.data() + PortText.size() || Port == 0 || Port > 65535) {
            return MakeError(ErrorCode::InvalidArgument, "The Jam server port isn't valid.");
        }
        Out.Port = static_cast<std::uint16_t>(Port);
    }
    Out.Host = Lower(Host);
    Out.BasePath = std::string(Path);
    if (!Out.bSecure && !Out.IsLoopback()) {
        return MakeError(ErrorCode::InvalidArgument, "Use https:// or wss://. Plain http:// and ws:// work only for localhost.");
    }
    return Out;
}

bool IsJoinToken(const std::string_view Token) { return Token.size() == 22 && std::all_of(Token.begin(), Token.end(), IsB64UrlChar); }

std::string BuildShareLink(const std::string_view JoinToken) { return std::format("unrecorded://jam/{}", JoinToken); }

Result<std::string> ParseJoinInput(std::string_view Text) {
    Text = Trim(Text);
    constexpr std::string_view Prefix = "unrecorded://jam/";
    if (Text.size() > Prefix.size() && Lower(Text.substr(0, Prefix.size())) == Prefix) {
        Text.remove_prefix(Prefix.size());
        while (!Text.empty() && Text.back() == '/') {
            Text.remove_suffix(1);
        }
    }
    if (!IsJoinToken(Text)) {
        return MakeError(ErrorCode::InvalidArgument, "That isn't a Jam link. It looks like unrecorded://jam/ followed by 22 letters and digits.");
    }
    return std::string(Text);
}

bool IsSafeWsPath(const std::string_view Path) {
    constexpr std::string_view Prefix = "/v1/rooms/";
    constexpr std::string_view Suffix = "/ws";
    if (Path.size() != Prefix.size() + 22 + Suffix.size() || !Path.starts_with(Prefix) || !Path.ends_with(Suffix)) {
        return false;
    }
    const std::string_view Id = Path.substr(Prefix.size(), 22);
    return std::all_of(Id.begin(), Id.end(), IsB64UrlChar);
}

} // namespace JamLink
} // namespace unsignedhx
