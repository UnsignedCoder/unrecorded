#include "engine/Public/Migration/OAuthLoopback.h"

#include <algorithm>
#include <format>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Migration/Pkce.h"

namespace unsignedhx {

namespace {
    /** Wall-clock limit for one request's head. */
    constexpr std::chrono::seconds RequestReadLimit{5};
    /** Largest request head accepted. */
    constexpr std::size_t MaxHeadBytes = 8192;

    /** Fixed answer pages: nothing from the request is ever echoed (no reflected markup). */
    constexpr const char* PageOk =
        "<!doctype html><meta charset=utf-8><title>Unrecorded</title><body style=\"font-family:sans-serif;background:#111;color:#eee;padding:48px\">"
        "<h1>Spotify is connected</h1><p>You can close this tab and go back to Unrecorded.</p>";
    constexpr const char* PageDeclined =
        "<!doctype html><meta charset=utf-8><title>Unrecorded</title><body style=\"font-family:sans-serif;background:#111;color:#eee;padding:48px\">"
        "<h1>Sign-in cancelled</h1><p>Nothing was connected. You can close this tab.</p>";
    constexpr const char* PageRefused =
        "<!doctype html><meta charset=utf-8><title>Unrecorded</title><body style=\"font-family:sans-serif;background:#111;color:#eee;padding:48px\">"
        "<h1>This link doesn't belong to this sign-in</h1><p>Start the Spotify sign-in again from Unrecorded.</p>";

    void SendPage(const SOCKET Client, const int Status, const char* Body) {
        const char* Reason = Status == 200 ? "OK" : Status == 404 ? "Not Found" : Status == 405 ? "Method Not Allowed" : "Bad Request";
        const std::string Text = Body ? Body : "";
        const std::string Response = std::format(
            "HTTP/1.1 {} {}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nCache-Control: no-store\r\n"
            "Referrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n"
            "X-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n{}",
            Status, Reason, Text.size(), Text);
        send(Client, Response.data(), static_cast<int>(Response.size()), 0);
        shutdown(Client, SD_SEND);
    }

    /**
     * Reads the request head (up to the blank line), at most 8 KB, within 5 s of wall-clock time
     * in total (not per recv: a client trickling a byte at a time can't hold the listener), and
     * never past Deadline or a stop request.
     */
    std::string ReadHead(const SOCKET Client, const std::chrono::steady_clock::time_point Deadline, const std::stop_token& Token) {
        const auto Until = std::min(Deadline, std::chrono::steady_clock::now() + RequestReadLimit);
        std::string Data;
        char Buffer[2048];
        while (Data.size() <= MaxHeadBytes) {
            if (Token.stop_requested() || std::chrono::steady_clock::now() >= Until) {
                return {};
            }
            fd_set Ready;
            FD_ZERO(&Ready);
            FD_SET(Client, &Ready);
            timeval Wait{0, 100'000};
            const int Count = select(0, &Ready, nullptr, nullptr, &Wait);
            if (Count < 0) {
                return {};
            }
            if (Count == 0) {
                continue;
            }
            const int N = recv(Client, Buffer, sizeof(Buffer), 0);
            if (N <= 0) {
                break;
            }
            Data.append(Buffer, static_cast<std::size_t>(N));
            if (Data.find("\r\n\r\n") != std::string::npos) {
                break;
            }
        }
        return Data.size() > MaxHeadBytes ? std::string() : Data;
    }
} // namespace

struct OAuthLoopbackListener::Impl {
    OAuthLoopbackOptions Options;
    SOCKET Listener = INVALID_SOCKET;
    std::uint16_t Port = 0;
    bool bUsed = false;
    bool bWsa = false;

    void Close() {
        if (Listener != INVALID_SOCKET) {
            closesocket(Listener);
            Listener = INVALID_SOCKET;
        }
    }

    ~Impl() {
        Close();
        if (bWsa) {
            WSACleanup();
        }
    }
};

int OAuthLoopbackListener::ParseRequestLine(const std::string& RequestHead, const std::string& Path, std::string& OutCode, std::string& OutState,
                                            std::string& OutError) {
    OutCode.clear();
    OutState.clear();
    OutError.clear();
    const std::size_t LineEnd = RequestHead.find("\r\n");
    const std::string Line = RequestHead.substr(0, LineEnd);
    if (!Line.starts_with("GET ")) {
        return Line.empty() ? 400 : 405;
    }
    const std::size_t TargetEnd = Line.find(' ', 4);
    if (TargetEnd == std::string::npos) {
        return 400;
    }
    const std::string Target = Line.substr(4, TargetEnd - 4);
    const std::size_t Question = Target.find('?');
    if (Target.substr(0, Question) != Path) {
        return 404;
    }
    if (Question == std::string::npos) {
        return 200;
    }
    std::string Query = Target.substr(Question + 1);
    if (const std::size_t Hash = Query.find('#'); Hash != std::string::npos) {
        Query.resize(Hash);
    }
    std::size_t Start = 0;
    while (Start <= Query.size()) {
        std::size_t End = Query.find('&', Start);
        if (End == std::string::npos) {
            End = Query.size();
        }
        const std::string Pair = Query.substr(Start, End - Start);
        const std::size_t Eq = Pair.find('=');
        const std::string Name = Pkce::FormDecode(Pair.substr(0, Eq));
        const std::string Value = Eq == std::string::npos ? std::string() : Pkce::FormDecode(Pair.substr(Eq + 1));
        // First occurrence wins: a duplicated parameter can't override the one Spotify put first.
        if (Name == "code" && OutCode.empty()) {
            OutCode = Value;
        } else if (Name == "state" && OutState.empty()) {
            OutState = Value;
        } else if (Name == "error" && OutError.empty()) {
            OutError = Value;
        }
        Start = End + 1;
    }
    return 200;
}

Result<std::unique_ptr<OAuthLoopbackListener>> OAuthLoopbackListener::Bind(const OAuthLoopbackOptions& Options) {
    if (Options.ExpectedState.size() < 16) {
        return MakeError(ErrorCode::InvalidArgument, "the sign-in state is missing");
    }
    if (Options.Path.empty() || Options.Path.front() != '/' || Options.Path.size() > 64 || Options.Path.find_first_of("?# ") != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "invalid redirect path");
    }
    std::unique_ptr<OAuthLoopbackListener> Self(new OAuthLoopbackListener());
    Self->Pimpl = std::make_unique<Impl>();
    Impl& I = *Self->Pimpl;
    I.Options = Options;
    WSADATA Data{};
    if (WSAStartup(MAKEWORD(2, 2), &Data) != 0) {
        return MakeError(ErrorCode::IoError, "Windows sockets are unavailable");
    }
    I.bWsa = true;
    I.Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (I.Listener == INVALID_SOCKET) {
        return MakeError(ErrorCode::IoError, "couldn't open the sign-in listener");
    }
    BOOL bExclusive = TRUE; // nobody else may bind (or hijack) this port while we listen
    setsockopt(I.Listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&bExclusive), sizeof(bExclusive));
    sockaddr_in Addr{};
    Addr.sin_family = AF_INET;
    Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only
    Addr.sin_port = htons(Options.Port);
    if (bind(I.Listener, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) != 0 || listen(I.Listener, 4) != 0) {
        return MakeError(ErrorCode::IoError, std::format("port {} on 127.0.0.1 is in use; close the program using it or pick another port", Options.Port));
    }
    int Len = sizeof(Addr);
    getsockname(I.Listener, reinterpret_cast<sockaddr*>(&Addr), &Len);
    I.Port = ntohs(Addr.sin_port);
    return Self;
}

OAuthLoopbackListener::~OAuthLoopbackListener() = default;

std::uint16_t OAuthLoopbackListener::GetPort() const { return Pimpl->Port; }

std::string OAuthLoopbackListener::GetRedirectUri() const { return std::format("http://127.0.0.1:{}{}", Pimpl->Port, Pimpl->Options.Path); }

Result<std::string> OAuthLoopbackListener::WaitForCode(const std::stop_token& Token) {
    Impl& I = *Pimpl;
    if (I.bUsed || I.Listener == INVALID_SOCKET) {
        return MakeError(ErrorCode::InvalidState, "this sign-in was already used");
    }
    I.bUsed = true;
    const auto Deadline = std::chrono::steady_clock::now() + I.Options.Timeout;
    int Strays = 0;
    while (true) {
        if (Token.stop_requested()) {
            I.Close();
            return MakeError(ErrorCode::Cancelled, "sign-in cancelled");
        }
        if (std::chrono::steady_clock::now() >= Deadline) {
            I.Close();
            return MakeError(ErrorCode::Timeout, "the Spotify sign-in timed out");
        }
        fd_set Read;
        FD_ZERO(&Read);
        FD_SET(I.Listener, &Read);
        timeval Wait{0, 200'000};
        const int Ready = select(0, &Read, nullptr, nullptr, &Wait);
        if (Ready <= 0) {
            continue;
        }
        const SOCKET Client = accept(I.Listener, nullptr, nullptr);
        if (Client == INVALID_SOCKET) {
            continue;
        }
        const std::string Head = ReadHead(Client, Deadline, Token);
        std::string Code;
        std::string State;
        std::string Error;
        const int Status = ParseRequestLine(Head, I.Options.Path, Code, State, Error);
        if (Status != 200) {
            SendPage(Client, Status, nullptr);
            closesocket(Client);
            if (I.Options.MaxStrayRequests > 0 && ++Strays >= I.Options.MaxStrayRequests) {
                I.Close();
                return MakeError(ErrorCode::InvalidState, "too many unexpected requests on the sign-in listener");
            }
            continue;
        }
        if (!Pkce::ConstantTimeEquals(State, I.Options.ExpectedState)) {
            YTM_LOG(LogMigration, Warning, "Spotify sign-in: a callback with the wrong state was refused");
            SendPage(Client, 400, PageRefused);
            closesocket(Client);
            if (I.Options.MaxStrayRequests > 0 && ++Strays >= I.Options.MaxStrayRequests) {
                I.Close();
                return MakeError(ErrorCode::InvalidState, "too many unexpected requests on the sign-in listener");
            }
            continue;
        }
        if (!Error.empty()) {
            SendPage(Client, 200, PageDeclined);
            closesocket(Client);
            I.Close();
            return MakeError(ErrorCode::Cancelled, "the Spotify sign-in was declined");
        }
        if (Code.empty() || Code.size() > 2048) {
            SendPage(Client, 400, PageRefused);
            closesocket(Client);
            I.Close();
            return MakeError(ErrorCode::ParseError, "Spotify sent no usable authorization code");
        }
        SendPage(Client, 200, PageOk);
        closesocket(Client);
        I.Close(); // single use: a second request is refused by the OS from here on
        YTM_LOG(LogMigration, Info, "Spotify sign-in: callback received");
        return Code;
    }
}

} // namespace unsignedhx
