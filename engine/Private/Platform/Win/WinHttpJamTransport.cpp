#include "engine/Public/Jam/JamTransport.h"

#include <atomic>
#include <format>
#include <vector>

#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"

// WinHTTP transport for the Jam (ADR-0072): the app's transport on Windows. WinHTTP's WebSocket
// API is part of Windows and follows the system proxy. Its own sessions, with cookies, redirects
// and automatic logon off, keep it apart from the YouTube HttpClient. Android uses the curl
// transport (Private/Jam/CurlJamTransport.cpp, ADR-0275); both pass the same conformance suite
// (tests/engine/Jam/JamTransportConformanceTests.cpp), so keep their behaviour in step.

namespace unsignedhx {

namespace {
    std::wstring Widen(const std::string_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
        std::wstring Out(static_cast<std::size_t>(Size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
        return Out;
    }

    /** A parsed URL in WinHTTP terms. */
    struct Target {
        std::wstring Host;
        INTERNET_PORT Port = 0;
        std::wstring Path;
        bool bSecure = false;
        bool bLoopback = false;
    };

    Result<Target> Crack(std::string Url) {
        // WinHttpCrackUrl only knows http(s); ws(s) maps onto them for the upgrade request.
        if (Url.starts_with("wss://")) {
            Url = "https://" + Url.substr(6);
        } else if (Url.starts_with("ws://")) {
            Url = "http://" + Url.substr(5);
        }
        std::wstring Wide = Widen(Url);
        URL_COMPONENTS Parts{};
        Parts.dwStructSize = sizeof(Parts);
        Parts.dwHostNameLength = static_cast<DWORD>(-1);
        Parts.dwUrlPathLength = static_cast<DWORD>(-1);
        Parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(Wide.c_str(), static_cast<DWORD>(Wide.size()), 0, &Parts)) {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        Target Out;
        Out.bSecure = Parts.nScheme == INTERNET_SCHEME_HTTPS;
        Out.Host.assign(Parts.lpszHostName, Parts.dwHostNameLength);
        Out.Port = Parts.nPort;
        Out.Path.assign(Parts.lpszUrlPath, Parts.dwUrlPathLength);
        if (Out.Path.empty()) {
            Out.Path = L"/";
        }
        Out.bLoopback = Out.Host == L"localhost" || Out.Host == L"127.0.0.1" || Out.Host == L"[::1]" || Out.Host == L"::1";
        if (!Out.bSecure && !Out.bLoopback) {
            return MakeError(ErrorCode::InvalidArgument, "plain http/ws is allowed only for localhost");
        }
        return Out;
    }

    /** Closes a WinHTTP handle on scope exit. */
    struct HandleGuard {
        HINTERNET Handle = nullptr;
        ~HandleGuard() {
            if (Handle) {
                WinHttpCloseHandle(Handle);
            }
        }
    };

    /**
     * Hex SHA-256 of the DER of the leaf certificate the server presented on this request (after
     * WinHttpReceiveResponse), for the server-key channel binding (ADR-0190). "" if not TLS or
     * WinHTTP can't say.
     */
    std::string PeerCertSha256(HINTERNET Request, const bool bSecure) {
        if (!bSecure) {
            return {};
        }
        PCCERT_CONTEXT Cert = nullptr;
        DWORD Size = sizeof(Cert);
        if (!WinHttpQueryOption(Request, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &Cert, &Size) || !Cert) {
            return {};
        }
        std::string Out;
        if (Cert->pbCertEncoded && Cert->cbCertEncoded > 0) {
            Out = Hash::ToHex(Hash::Sha256(std::span<const std::uint8_t>(Cert->pbCertEncoded, Cert->cbCertEncoded)));
        }
        CertFreeCertificateContext(Cert);
        return Out;
    }

    void Harden(HINTERNET Request) {
        DWORD Features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
        WinHttpSetOption(Request, WINHTTP_OPTION_DISABLE_FEATURE, &Features, sizeof(Features));
        DWORD Logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
        WinHttpSetOption(Request, WINHTTP_OPTION_AUTOLOGON_POLICY, &Logon, sizeof(Logon));
    }

    /** One upgraded socket. */
    class WinHttpJamWebSocket final : public IJamWebSocket {
    public:
        WinHttpJamWebSocket(HINTERNET InSocket, std::string InCertSha256) : Socket(InSocket), CertSha256(std::move(InCertSha256)) {}
        ~WinHttpJamWebSocket() override { Abort(); }

        Result<void> SendText(const std::string_view Text) override {
            HINTERNET H = Socket.load();
            if (!H) {
                return MakeError(ErrorCode::NetworkUnavailable, "socket closed");
            }
            const DWORD Err = WinHttpWebSocketSend(H, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, const_cast<char*>(Text.data()), static_cast<DWORD>(Text.size()));
            if (Err != NO_ERROR) {
                return MakeError(ErrorCode::NetworkUnavailable, std::format("send failed ({})", Err));
            }
            return {};
        }

        Result<JamWsMessage> Receive(const std::size_t MaxBytes) override {
            JamWsMessage Out;
            std::vector<char> Buffer(16 * 1024);
            for (;;) {
                HINTERNET H = Socket.load();
                if (!H) {
                    Out.bClosed = true;
                    Out.CloseCode = 1006;
                    return Out;
                }
                DWORD Read = 0;
                WINHTTP_WEB_SOCKET_BUFFER_TYPE Type{};
                const DWORD Err = WinHttpWebSocketReceive(H, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Read, &Type);
                if (Err != NO_ERROR) {
                    Out.bClosed = true;
                    Out.CloseCode = 1006;
                    return Out;
                }
                switch (Type) {
                    case WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE:
                    case WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE:
                        Out.Text.append(Buffer.data(), Read);
                        if (Out.Text.size() > MaxBytes) {
                            Close(1009);
                            Out.Text.clear();
                            Out.bClosed = true;
                            Out.CloseCode = 1009;
                            return Out;
                        }
                        if (Type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                            return Out;
                        }
                        break;
                    case WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE:
                    case WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE:
                        // The protocol is text only; a binary frame is a protocol violation.
                        Close(1003);
                        Out.Text.clear();
                        Out.bClosed = true;
                        Out.CloseCode = 1003;
                        return Out;
                    case WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE: {
                        USHORT Status = 1005;
                        DWORD ReasonLen = 0;
                        BYTE Reason[128];
                        WinHttpWebSocketQueryCloseStatus(H, &Status, Reason, sizeof(Reason), &ReasonLen);
                        Out.Text.clear();
                        Out.bClosed = true;
                        Out.CloseCode = Status;
                        return Out;
                    }
                }
            }
        }

        void Close(const std::uint16_t Code) override {
            if (HINTERNET H = Socket.load()) {
                WinHttpWebSocketShutdown(H, Code, nullptr, 0);
            }
        }

        void Abort() override {
            if (HINTERNET H = Socket.exchange(nullptr)) {
                WinHttpCloseHandle(H);
            }
        }

        std::string GetTlsCertSha256() const override { return CertSha256; }

    private:
        /** The WebSocket handle; null once aborted. */
        std::atomic<HINTERNET> Socket;
        /** The TLS leaf the upgrade request saw (immutable). */
        const std::string CertSha256;
    };

    class WinHttpJamTransport final : public IJamTransport {
    public:
        WinHttpJamTransport() {
            // Remote servers honour the system proxy; loopback never goes through one.
            Proxied = WinHttpOpen(L"Unrecorded-Jam/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            Direct = WinHttpOpen(L"Unrecorded-Jam/1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            for (HINTERNET Session : {Proxied, Direct}) {
                if (!Session) {
                    continue;
                }
                DWORD Protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
                Protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
                WinHttpSetOption(Session, WINHTTP_OPTION_SECURE_PROTOCOLS, &Protocols, sizeof(Protocols));
            }
        }

        ~WinHttpJamTransport() override {
            for (HINTERNET Session : {Proxied, Direct}) {
                if (Session) {
                    WinHttpCloseHandle(Session);
                }
            }
        }

        Result<JamHttpResponse> Request(const std::string_view Method, const std::string& Url, const std::string& Body, const std::chrono::milliseconds Timeout) override {
            Result<Target> T = Crack(Url);
            if (!T) {
                return std::unexpected(T.error());
            }
            HINTERNET Session = T->bLoopback ? Direct : Proxied;
            if (!Session) {
                return MakeError(ErrorCode::NetworkUnavailable, "WinHTTP unavailable");
            }
            HandleGuard Connection{WinHttpConnect(Session, T->Host.c_str(), T->Port, 0)};
            if (!Connection.Handle) {
                return MakeError(ErrorCode::NetworkUnavailable, std::format("connect failed ({})", GetLastError()));
            }
            const std::wstring Verb = Widen(Method);
            HandleGuard Req{WinHttpOpenRequest(Connection.Handle, Verb.c_str(), T->Path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               T->bSecure ? WINHTTP_FLAG_SECURE : 0)};
            if (!Req.Handle) {
                return MakeError(ErrorCode::NetworkUnavailable, "request failed");
            }
            Harden(Req.Handle);
            const int Ms = static_cast<int>(Timeout.count());
            WinHttpSetTimeouts(Req.Handle, Ms, Ms, Ms, Ms);
            const std::wstring Headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
            if (!WinHttpSendRequest(Req.Handle, Headers.c_str(), static_cast<DWORD>(Headers.size()), const_cast<char*>(Body.data()), static_cast<DWORD>(Body.size()),
                                    static_cast<DWORD>(Body.size()), 0)
                || !WinHttpReceiveResponse(Req.Handle, nullptr)) {
                const DWORD Err = GetLastError();
                return MakeError(Err == ERROR_WINHTTP_TIMEOUT ? ErrorCode::Timeout : ErrorCode::NetworkUnavailable, std::format("Jam server unreachable ({})", Err));
            }
            DWORD Status = 0;
            DWORD Size = sizeof(Status);
            WinHttpQueryHeaders(Req.Handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &Status, &Size, WINHTTP_NO_HEADER_INDEX);
            JamHttpResponse Out;
            Out.Status = static_cast<int>(Status);
            Out.TlsCertSha256 = PeerCertSha256(Req.Handle, T->bSecure);
            for (;;) {
                DWORD Available = 0;
                if (!WinHttpQueryDataAvailable(Req.Handle, &Available) || Available == 0) {
                    break;
                }
                if (Out.Body.size() + Available > MaxBodyBytes) {
                    return MakeError(ErrorCode::IoError, "Jam server response too large");
                }
                const std::size_t Old = Out.Body.size();
                Out.Body.resize(Old + Available);
                DWORD Read = 0;
                if (!WinHttpReadData(Req.Handle, Out.Body.data() + Old, Available, &Read)) {
                    return MakeError(ErrorCode::NetworkUnavailable, "read failed");
                }
                Out.Body.resize(Old + Read);
            }
            return Out;
        }

        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string& Url, const std::chrono::milliseconds Timeout) override {
            Result<Target> T = Crack(Url);
            if (!T) {
                return std::unexpected(T.error());
            }
            HINTERNET Session = T->bLoopback ? Direct : Proxied;
            if (!Session) {
                return MakeError(ErrorCode::NetworkUnavailable, "WinHTTP unavailable");
            }
            HandleGuard Connection{WinHttpConnect(Session, T->Host.c_str(), T->Port, 0)};
            if (!Connection.Handle) {
                return MakeError(ErrorCode::NetworkUnavailable, "connect failed");
            }
            HandleGuard Req{WinHttpOpenRequest(Connection.Handle, L"GET", T->Path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               T->bSecure ? WINHTTP_FLAG_SECURE : 0)};
            if (!Req.Handle) {
                return MakeError(ErrorCode::NetworkUnavailable, "request failed");
            }
            Harden(Req.Handle);
            const int Ms = static_cast<int>(Timeout.count());
            // The upgrade response is bounded by Timeout too (a silent server must not hang Connect;
            // the conformance suite caught this). The receive timeout goes to 0 after the upgrade.
            WinHttpSetTimeouts(Req.Handle, Ms, Ms, Ms, Ms);
            if (!WinHttpSetOption(Req.Handle, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
                return MakeError(ErrorCode::NetworkUnavailable, "WebSocket upgrade unsupported");
            }
            if (!WinHttpSendRequest(Req.Handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(Req.Handle, nullptr)) {
                const DWORD Err = GetLastError();
                return MakeError(Err == ERROR_WINHTTP_TIMEOUT ? ErrorCode::Timeout : ErrorCode::NetworkUnavailable, std::format("Jam server unreachable ({})", Err));
            }
            DWORD Status = 0;
            DWORD Size = sizeof(Status);
            WinHttpQueryHeaders(Req.Handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &Status, &Size, WINHTTP_NO_HEADER_INDEX);
            if (Status != 101) {
                return MakeError(ErrorCode::HttpError, std::format("WebSocket upgrade refused ({})", Status), static_cast<int>(Status));
            }
            // Read before the upgrade: the request handle is what knows the TLS session.
            std::string CertSha256 = PeerCertSha256(Req.Handle, T->bSecure);
            // Receive has no timeout once upgraded: liveness is the client's ping/pong watchdog.
            DWORD NoTimeout = 0;
            WinHttpSetOption(Req.Handle, WINHTTP_OPTION_RECEIVE_TIMEOUT, &NoTimeout, sizeof(NoTimeout));
            HINTERNET Socket = WinHttpWebSocketCompleteUpgrade(Req.Handle, 0);
            if (!Socket) {
                return MakeError(ErrorCode::NetworkUnavailable, "WebSocket upgrade failed");
            }
            WinHttpSetOption(Socket, WINHTTP_OPTION_RECEIVE_TIMEOUT, &NoTimeout, sizeof(NoTimeout));
            return std::unique_ptr<IJamWebSocket>(std::make_unique<WinHttpJamWebSocket>(Socket, std::move(CertSha256)));
        }

    private:
        /** Session that follows the system proxy (remote servers). */
        HINTERNET Proxied = nullptr;
        /** Session without a proxy (loopback). */
        HINTERNET Direct = nullptr;
    };
} // namespace

std::unique_ptr<IJamTransport> CreateJamTransport() { return std::make_unique<WinHttpJamTransport>(); }

} // namespace unsignedhx
