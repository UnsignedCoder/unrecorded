#include "engine/Public/Jam/CurlJamTransport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

#include <curl/curl.h>

#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Jam/JamIdentity.h"

// The Jam/Connect transport on libcurl (ADR-0275): CreateJamTransport() on POSIX and Android,
// and a test-only twin of the WinHTTP transport on Windows. It behaves like
// Platform/Win/WinHttpJamTransport.cpp on purpose, so the same conformance suite
// (tests/engine/Jam/JamTransportConformanceTests.cpp) passes on both:
//   - REST: one fresh easy handle per call (no connection or TLS session reuse, so every call
//     sees the server's certificate), the whole-request timeout, the body capped at MaxBodyBytes,
//     no redirects, cookies (compiled out), authentication or Origin.
//   - WebSocket: CURLOPT_CONNECT_ONLY = 2, then curl_ws_send / curl_ws_recv on a non-blocking
//     socket. One reader blocks in Receive, one writer in SendText (blocking until the whole
//     message is handed to the socket, like WinHttpWebSocketSend: that is the back-pressure;
//     the send timeout, like WinHTTP's, fails only a send that makes no progress for that long
//     (ADR-0352)), and Abort from any thread wakes both through curl_multi_wakeup. Calls into the easy handle
//     are serialised by a mutex that is never held while waiting.
//   - TLS: TLS 1.2+, the leaf certificate's SHA-256 from CURLINFO_CERTINFO (curl puts the
//     peer's leaf first on every backend, Schannel included) for the ADR-0190 channel binding.

namespace unsignedhx {

namespace {
    /** curl_global_init before the first handle (HttpClient does the same for its own). */
    void EnsureCurlGlobalInit() {
        static std::once_flag Once;
        std::call_once(Once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    }

    /** Owns an easy handle. */
    struct EasyDeleter {
        void operator()(CURL* Easy) const { curl_easy_cleanup(Easy); }
    };
    /** Owns a header list. */
    struct SlistDeleter {
        void operator()(curl_slist* List) const { curl_slist_free_all(List); }
    };
    /** Owns a URL handle. */
    struct UrlDeleter {
        void operator()(CURLU* Url) const { curl_url_cleanup(Url); }
    };

    /** What the transport needs to know about a Jam URL. */
    struct Target {
        /** The URL curl gets, scheme rewritten for the call (http(s) for REST, ws(s) for sockets). */
        std::string Url;
        /** TLS (https/wss). */
        bool bSecure = false;
        /** localhost, 127.0.0.1 or [::1]: no proxy, and the only place plain http/ws may go. */
        bool bLoopback = false;
    };

    /**
     * Parses and checks a Jam URL like WinHttpJamTransport's Crack: http(s) and ws(s) only,
     * plain only for loopback. bSocket picks the scheme the call uses (ws(s) or http(s)).
     */
    Result<Target> ParseTarget(const std::string& Url, const bool bSocket) {
        std::unique_ptr<CURLU, UrlDeleter> Handle(curl_url());
        if (!Handle || curl_url_set(Handle.get(), CURLUPART_URL, Url.c_str(), CURLU_NON_SUPPORT_SCHEME) != CURLUE_OK) {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        char* RawScheme = nullptr;
        char* RawHost = nullptr;
        if (curl_url_get(Handle.get(), CURLUPART_SCHEME, &RawScheme, 0) != CURLUE_OK || curl_url_get(Handle.get(), CURLUPART_HOST, &RawHost, 0) != CURLUE_OK) {
            curl_free(RawScheme);
            curl_free(RawHost);
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        const std::string Scheme = RawScheme;
        const std::string Host = RawHost;
        curl_free(RawScheme);
        curl_free(RawHost);

        Target Out;
        if (Scheme == "https" || Scheme == "wss") {
            Out.bSecure = true;
        } else if (Scheme != "http" && Scheme != "ws") {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        Out.bLoopback = Host == "localhost" || Host == "127.0.0.1" || Host == "[::1]" || Host == "::1";
        if (!Out.bSecure && !Out.bLoopback) {
            return MakeError(ErrorCode::InvalidArgument, "plain http/ws is allowed only for localhost");
        }
        const char* Wanted = bSocket ? (Out.bSecure ? "wss" : "ws") : (Out.bSecure ? "https" : "http");
        if (curl_url_set(Handle.get(), CURLUPART_SCHEME, Wanted, CURLU_NON_SUPPORT_SCHEME) != CURLUE_OK) {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        char* Full = nullptr;
        if (curl_url_get(Handle.get(), CURLUPART_URL, &Full, 0) != CURLUE_OK) {
            return MakeError(ErrorCode::InvalidArgument, "bad Jam URL");
        }
        Out.Url = Full;
        curl_free(Full);
        return Out;
    }

    /** Standard base64 (as in a PEM body) to bytes; whitespace and padding are skipped. */
    Result<std::vector<std::uint8_t>> DecodePemBase64(const std::string_view Body) {
        std::string UrlForm;
        UrlForm.reserve(Body.size());
        for (const char C : Body) {
            if (C == '+') {
                UrlForm.push_back('-');
            } else if (C == '/') {
                UrlForm.push_back('_');
            } else if (C == '=' || C == '\r' || C == '\n' || C == ' ' || C == '\t') {
                continue;
            } else {
                UrlForm.push_back(C);
            }
        }
        return Base64UrlDecode(UrlForm);
    }

    /**
     * Lower-case hex SHA-256 of the DER of the leaf certificate (CURLINFO_CERTINFO entry 0, its
     * "Cert:" PEM). "" when there is none (plain http/ws, or the backend can't say).
     */
    std::string LeafCertSha256(CURL* Easy) {
        curl_certinfo* Info = nullptr;
        if (curl_easy_getinfo(Easy, CURLINFO_CERTINFO, &Info) != CURLE_OK || !Info || Info->num_of_certs < 1 || !Info->certinfo) {
            return {};
        }
        static constexpr std::string_view Begin = "-----BEGIN CERTIFICATE-----";
        static constexpr std::string_view End = "-----END CERTIFICATE-----";
        for (const curl_slist* Item = Info->certinfo[0]; Item; Item = Item->next) {
            const std::string_view Line = Item->data ? Item->data : "";
            if (!Line.starts_with("Cert:")) {
                continue;
            }
            const std::size_t From = Line.find(Begin);
            const std::size_t To = Line.find(End);
            if (From == std::string_view::npos || To == std::string_view::npos || To < From) {
                return {};
            }
            const Result<std::vector<std::uint8_t>> Der = DecodePemBase64(Line.substr(From + Begin.size(), To - From - Begin.size()));
            if (!Der || Der->empty()) {
                return {};
            }
            return Hash::ToHex(Hash::Sha256(std::span<const std::uint8_t>(Der->data(), Der->size())));
        }
        return {};
    }

    /** Milliseconds as curl's long, at least 1 (0 would mean "no timeout" to curl). */
    long ToCurlMs(const std::chrono::milliseconds Ms) { return static_cast<long>(std::clamp<long long>(Ms.count(), 1, 24LL * 3600 * 1000)); }

    /** One upgraded socket. */
    class CurlJamWebSocket final : public IJamWebSocket {
    public:
        /**
         * @param InEasy The connected CONNECT_ONLY handle (owned from here on).
         * @param InSocket Its socket (CURLINFO_ACTIVESOCKET).
         * @param InCertSha256 The TLS leaf seen during the upgrade ("" for ws).
         * @param InSendTimeout How long one SendText may wait for the socket to drain (WinHTTP's send timeout).
         */
        CurlJamWebSocket(CURL* InEasy, const curl_socket_t InSocket, std::string InCertSha256, const std::chrono::milliseconds InSendTimeout)
            : Easy(InEasy), Socket(InSocket), CertSha256(std::move(InCertSha256)), SendTimeout(InSendTimeout), ReadWait(curl_multi_init()), WriteWait(curl_multi_init()) {}

        ~CurlJamWebSocket() override {
            Abort();
            curl_multi_cleanup(ReadWait);
            curl_multi_cleanup(WriteWait);
        }

        CurlJamWebSocket(const CurlJamWebSocket&) = delete;
        CurlJamWebSocket& operator=(const CurlJamWebSocket&) = delete;

        Result<void> SendText(const std::string_view Text) override {
            // One message at a time: Close() can come from the reader while a send waits.
            std::scoped_lock Serial(SendMutex);
            // SendTimeout bounds a stall (no byte accepted), not the whole message, as WinHTTP's
            // send timeout does: a large message to a slow but reading peer must not fail.
            auto Deadline = std::chrono::steady_clock::now() + SendTimeout;
            std::size_t Offset = 0;
            for (;;) {
                CURLcode Code = CURLE_OK;
                std::size_t Sent = 0;
                {
                    std::scoped_lock Lock(CurlMutex);
                    if (bAborted.load() || !Easy) {
                        return MakeError(ErrorCode::NetworkUnavailable, "socket closed");
                    }
                    Code = curl_ws_send(Easy, Text.data() + Offset, Text.size() - Offset, &Sent, 0, CURLWS_TEXT);
                }
                if (Code == CURLE_OK) {
                    Offset += Sent;
                    if (Offset >= Text.size()) {
                        return {};
                    }
                    if (Sent > 0) {
                        Deadline = std::chrono::steady_clock::now() + SendTimeout; // progress: the stall clock restarts
                        continue;
                    }
                } else if (Code != CURLE_AGAIN) {
                    return MakeError(ErrorCode::NetworkUnavailable, std::format("send failed ({})", curl_easy_strerror(Code)));
                }
                // The socket is full: wait (outside the lock, so the reader keeps reading) and
                // retry. CURLE_AGAIN means "the same data again" (curl_ws_send(3)).
                const auto Left = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - std::chrono::steady_clock::now());
                if (Left.count() <= 0) {
                    return MakeError(ErrorCode::Timeout, "send timed out");
                }
                if (!Wait(WriteWait, CURL_WAIT_POLLOUT, Left)) {
                    return MakeError(ErrorCode::NetworkUnavailable, "socket closed");
                }
            }
        }

        Result<JamWsMessage> Receive(const std::size_t MaxBytes) override {
            JamWsMessage Out;
            std::string CloseFrame;
            for (;;) {
                CURLcode Code = CURLE_OK;
                std::size_t Got = 0;
                int Flags = 0;
                curl_off_t BytesLeft = 0;
                {
                    std::scoped_lock Lock(CurlMutex);
                    if (bAborted.load() || !Easy) {
                        return Dropped();
                    }
                    const curl_ws_frame* Meta = nullptr;
                    Code = curl_ws_recv(Easy, Buffer.data(), Buffer.size(), &Got, &Meta);
                    if (Code == CURLE_OK && Meta) {
                        Flags = Meta->flags;
                        BytesLeft = Meta->bytesleft;
                    }
                }
                if (Code == CURLE_AGAIN) {
                    // Liveness is the client's ping/pong watchdog, as with WinHTTP (no receive
                    // timeout); the long wait only bounds one poll, Abort wakes it at once.
                    if (!Wait(ReadWait, CURL_WAIT_POLLIN, std::chrono::seconds(30))) {
                        return Dropped();
                    }
                    continue;
                }
                if (Code != CURLE_OK) {
                    return Dropped(); // CURLE_GOT_NOTHING (peer gone without a close frame) and friends
                }
                if ((Flags & CURLWS_CLOSE) != 0) {
                    CloseFrame.append(Buffer.data(), Got);
                    if (BytesLeft > 0) {
                        continue;
                    }
                    Out.bClosed = true;
                    Out.CloseCode = CloseFrame.size() >= 2
                        ? static_cast<std::uint16_t>((static_cast<std::uint8_t>(CloseFrame[0]) << 8) | static_cast<std::uint8_t>(CloseFrame[1]))
                        : std::uint16_t{1005};
                    Out.Text.clear();
                    return Out;
                }
                if ((Flags & (CURLWS_PING | CURLWS_PONG)) != 0) {
                    continue; // curl answers pings itself
                }
                if ((Flags & CURLWS_BINARY) != 0) {
                    // The protocol is text only; a binary frame is a protocol violation.
                    return CloseWith(1003);
                }
                if ((Flags & CURLWS_TEXT) == 0) {
                    continue;
                }
                Out.Text.append(Buffer.data(), Got);
                if (Out.Text.size() > MaxBytes || static_cast<std::size_t>(BytesLeft) > MaxBytes - Out.Text.size()) {
                    return CloseWith(1009);
                }
                if (BytesLeft == 0 && (Flags & CURLWS_CONT) == 0) {
                    return Out;
                }
            }
        }

        void Close(const std::uint16_t Code) override {
            const std::array<std::uint8_t, 2> Payload = {static_cast<std::uint8_t>(Code >> 8), static_cast<std::uint8_t>(Code & 0xFF)};
            std::scoped_lock Lock(CurlMutex);
            if (bAborted.load() || !Easy) {
                return;
            }
            std::size_t Sent = 0;
            // Best effort, like WinHttpWebSocketShutdown: a full socket drops the close frame.
            (void)curl_ws_send(Easy, Payload.data(), Payload.size(), &Sent, 0, CURLWS_CLOSE);
        }

        void Abort() override {
            if (bAborted.exchange(true)) {
                return;
            }
            // Wake both waiters first (curl_multi_wakeup is the one call safe from any thread),
            // then close the connection; neither waiter touches the handle once it sees bAborted.
            if (ReadWait) {
                curl_multi_wakeup(ReadWait);
            }
            if (WriteWait) {
                curl_multi_wakeup(WriteWait);
            }
            std::scoped_lock Lock(CurlMutex);
            if (Easy) {
                curl_easy_cleanup(Easy);
                Easy = nullptr;
            }
        }

        std::string GetTlsCertSha256() const override { return CertSha256; }

    private:
        /** A dropped connection: closed, 1006. */
        static JamWsMessage Dropped() {
            JamWsMessage Out;
            Out.bClosed = true;
            Out.CloseCode = 1006;
            return Out;
        }

        /** Sends a close frame with Code and reports the socket closed with it. */
        JamWsMessage CloseWith(const std::uint16_t Code) {
            Close(Code);
            JamWsMessage Out;
            Out.bClosed = true;
            Out.CloseCode = Code;
            return Out;
        }

        /**
         * Waits until the socket is readable or writable (Events), Abort wakes it, or Timeout
         * passes. False once aborted or when the wait itself fails.
         */
        bool Wait(CURLM* Waiter, const short Events, const std::chrono::milliseconds Timeout) {
            if (bAborted.load() || !Waiter) {
                return false;
            }
            curl_waitfd Fd{};
            Fd.fd = Socket;
            Fd.events = Events;
            const int Ms = static_cast<int>(std::clamp<long long>(Timeout.count(), 1, 60'000));
            const CURLMcode Code = curl_multi_poll(Waiter, &Fd, 1, Ms, nullptr);
            return Code == CURLM_OK && !bAborted.load();
        }

        /** The connection; null once aborted. Guarded by CurlMutex. */
        CURL* Easy = nullptr;
        /** Its socket, for the waits (stale after Abort, which the waits check first). */
        const curl_socket_t Socket;
        /** The TLS leaf the upgrade saw (immutable). */
        const std::string CertSha256;
        /** How long one SendText waits for room in the socket. */
        const std::chrono::milliseconds SendTimeout;
        /** Empty multi handle the reader waits on (extra fd + wakeup). */
        CURLM* ReadWait = nullptr;
        /** Empty multi handle the writer waits on. */
        CURLM* WriteWait = nullptr;
        /** Serialises every call into Easy (curl handles aren't thread-safe). */
        std::mutex CurlMutex;
        /** One SendText at a time. */
        std::mutex SendMutex;
        /** Set once by Abort. */
        std::atomic<bool> bAborted{false};
        /** Receive buffer (reader thread only). */
        std::array<char, 16 * 1024> Buffer{};
    };

    /** Write callback state for REST. */
    struct BodySink {
        /** Where the body goes. */
        std::string* Body = nullptr;
        /** Set when the body passed MaxBodyBytes (the transfer is then aborted). */
        bool bTooLarge = false;
    };

    std::size_t WriteBody(char* Data, std::size_t Size, std::size_t Count, void* User) {
        auto* Sink = static_cast<BodySink*>(User);
        const std::size_t Bytes = Size * Count;
        if (Sink->Body->size() + Bytes > IJamTransport::MaxBodyBytes) {
            Sink->bTooLarge = true;
            return 0; // CURLE_WRITE_ERROR
        }
        Sink->Body->append(Data, Bytes);
        return Bytes;
    }

    class CurlJamTransport final : public IJamTransport {
    public:
        explicit CurlJamTransport(CurlJamTransportOptions InOptions) : Options(std::move(InOptions)) { EnsureCurlGlobalInit(); }

        Result<JamHttpResponse> Request(const std::string_view Method, const std::string& Url, const std::string& Body, const std::chrono::milliseconds Timeout) override {
            Result<Target> T = ParseTarget(Url, false);
            if (!T) {
                return std::unexpected(T.error());
            }
            std::unique_ptr<CURL, EasyDeleter> Easy(curl_easy_init());
            if (!Easy) {
                return MakeError(ErrorCode::NetworkUnavailable, "curl unavailable");
            }
            Harden(Easy.get(), *T, false);
            curl_easy_setopt(Easy.get(), CURLOPT_TIMEOUT_MS, ToCurlMs(Timeout));
            curl_easy_setopt(Easy.get(), CURLOPT_CONNECTTIMEOUT_MS, ToCurlMs(Timeout));
            std::unique_ptr<curl_slist, SlistDeleter> Headers(curl_slist_append(nullptr, "Content-Type: application/json"));
            curl_slist_append(Headers.get(), "Accept: application/json");
            curl_slist_append(Headers.get(), "Expect:");
            curl_easy_setopt(Easy.get(), CURLOPT_HTTPHEADER, Headers.get());
            if (Method == "GET") {
                curl_easy_setopt(Easy.get(), CURLOPT_HTTPGET, 1L);
            } else {
                const std::string Verb(Method);
                if (Method != "POST") {
                    curl_easy_setopt(Easy.get(), CURLOPT_CUSTOMREQUEST, Verb.c_str());
                }
                curl_easy_setopt(Easy.get(), CURLOPT_POST, 1L);
                curl_easy_setopt(Easy.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(Body.size()));
                curl_easy_setopt(Easy.get(), CURLOPT_POSTFIELDS, Body.data());
            }
            JamHttpResponse Out;
            BodySink Sink{.Body = &Out.Body};
            curl_easy_setopt(Easy.get(), CURLOPT_WRITEFUNCTION, &WriteBody);
            curl_easy_setopt(Easy.get(), CURLOPT_WRITEDATA, &Sink);
            const CURLcode Code = curl_easy_perform(Easy.get());
            if (Sink.bTooLarge) {
                return MakeError(ErrorCode::IoError, "Jam server response too large");
            }
            if (Code != CURLE_OK) {
                return MakeError(Code == CURLE_OPERATION_TIMEDOUT ? ErrorCode::Timeout : ErrorCode::NetworkUnavailable,
                                 std::format("Jam server unreachable ({})", curl_easy_strerror(Code)));
            }
            long Status = 0;
            curl_easy_getinfo(Easy.get(), CURLINFO_RESPONSE_CODE, &Status);
            Out.Status = static_cast<int>(Status);
            Out.TlsCertSha256 = T->bSecure ? LeafCertSha256(Easy.get()) : std::string();
            return Out;
        }

        Result<std::unique_ptr<IJamWebSocket>> Connect(const std::string& Url, const std::chrono::milliseconds Timeout) override {
            Result<Target> T = ParseTarget(Url, true);
            if (!T) {
                return std::unexpected(T.error());
            }
            std::unique_ptr<CURL, EasyDeleter> Easy(curl_easy_init());
            if (!Easy) {
                return MakeError(ErrorCode::NetworkUnavailable, "curl unavailable");
            }
            Harden(Easy.get(), *T, true);
            curl_easy_setopt(Easy.get(), CURLOPT_CONNECT_ONLY, 2L); // connect, upgrade, hand back
            curl_easy_setopt(Easy.get(), CURLOPT_TIMEOUT_MS, ToCurlMs(Timeout));
            curl_easy_setopt(Easy.get(), CURLOPT_CONNECTTIMEOUT_MS, ToCurlMs(Timeout));
            const CURLcode Code = curl_easy_perform(Easy.get());
            long Status = 0;
            curl_easy_getinfo(Easy.get(), CURLINFO_RESPONSE_CODE, &Status);
            if (Status != 0 && Status != 101) {
                return MakeError(ErrorCode::HttpError, std::format("WebSocket upgrade refused ({})", Status), static_cast<int>(Status));
            }
            if (Code != CURLE_OK) {
                return MakeError(Code == CURLE_OPERATION_TIMEDOUT ? ErrorCode::Timeout : ErrorCode::NetworkUnavailable,
                                 std::format("Jam server unreachable ({})", curl_easy_strerror(Code)));
            }
            if (Status != 101) {
                return MakeError(ErrorCode::NetworkUnavailable, "WebSocket upgrade failed");
            }
            curl_socket_t Socket = CURL_SOCKET_BAD;
            if (curl_easy_getinfo(Easy.get(), CURLINFO_ACTIVESOCKET, &Socket) != CURLE_OK || Socket == CURL_SOCKET_BAD) {
                return MakeError(ErrorCode::NetworkUnavailable, "WebSocket upgrade failed");
            }
            std::string CertSha256 = T->bSecure ? LeafCertSha256(Easy.get()) : std::string();
            // The timeouts were for connect and upgrade; the open socket has none (the client's
            // ping/pong watchdog decides when it is dead), as with WinHTTP.
            curl_easy_setopt(Easy.get(), CURLOPT_TIMEOUT_MS, 0L);
            return std::unique_ptr<IJamWebSocket>(std::make_unique<CurlJamWebSocket>(Easy.release(), Socket, std::move(CertSha256), Timeout));
        }

    private:
        /** The settings every Jam handle gets (see the file comment). */
        void Harden(CURL* Easy, const Target& T, const bool bSocket) const {
            curl_easy_setopt(Easy, CURLOPT_URL, T.Url.c_str());
            curl_easy_setopt(Easy, CURLOPT_PROTOCOLS_STR, bSocket ? (T.bSecure ? "wss" : "ws") : (T.bSecure ? "https" : "http"));
            curl_easy_setopt(Easy, CURLOPT_FOLLOWLOCATION, 0L);
            curl_easy_setopt(Easy, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(Easy, CURLOPT_USERAGENT, "Unrecorded-Jam/1");
            curl_easy_setopt(Easy, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
            curl_easy_setopt(Easy, CURLOPT_SSL_VERIFYPEER, 1L);
            curl_easy_setopt(Easy, CURLOPT_SSL_VERIFYHOST, 2L);
            // A resumed TLS session carries no certificate, so CERTINFO would be empty: always a
            // full handshake (the handle is fresh anyway; this makes it explicit).
            curl_easy_setopt(Easy, CURLOPT_SSL_SESSIONID_CACHE, 0L);
            curl_easy_setopt(Easy, CURLOPT_CERTINFO, T.bSecure ? 1L : 0L);
            if (!Options.CaBundlePem.empty()) {
                curl_blob Blob{};
                Blob.data = const_cast<char*>(Options.CaBundlePem.data());
                Blob.len = Options.CaBundlePem.size();
                Blob.flags = CURL_BLOB_COPY;
                curl_easy_setopt(Easy, CURLOPT_CAINFO_BLOB, &Blob);
                curl_easy_setopt(Easy, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
            }
            if (T.bLoopback) {
                curl_easy_setopt(Easy, CURLOPT_PROXY, ""); // loopback never goes through a proxy
            }
        }

        /** Trust settings. */
        const CurlJamTransportOptions Options;
    };
} // namespace

std::unique_ptr<IJamTransport> CreateCurlJamTransport(CurlJamTransportOptions Options) { return std::make_unique<CurlJamTransport>(std::move(Options)); }

} // namespace unsignedhx
