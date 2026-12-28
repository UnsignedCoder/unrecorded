#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief HTTP method subset the engine needs. */
    enum class HttpMethod : std::uint8_t {
        Get,
        Post,
        Head,
        /** v17 (Spotify Web API library writes): body sent like POST. */
        Put,
        /** v17 (Spotify Web API removals): body sent like POST when not empty. */
        Delete,
    };

    /**
     * @brief Whether HttpClient may send a request a second time (ADR-0236).
     *
     * A retry after the server saw the request repeats its effect: a second playlist, a second
     * "add to playlist". Only a request that can't have reached the server is safe to resend
     * when it changes something.
     */
    enum class HttpReplay : std::uint8_t {
        /** By method: GET, HEAD, PUT and DELETE are idempotent (RFC 9110 9.2.2), POST is not. */
        ByMethod,
        /** Safe to send again: retried on network errors, timeouts, 429 and 5xx. */
        Idempotent,
        /**
         * Changes something on the server: retried only when the connection never opened (DNS
         * or connect failure), so the server can't have seen it. Never on a timeout, a reset
         * after sending, 429 or 5xx.
         */
        NotIdempotent,
    };

    /**
     * @brief One HTTP request.
     *
     * Header names are case-insensitive on the wire; keep them in canonical case here.
     */
    struct HttpRequest {
        /** GET, POST, HEAD, PUT or DELETE. */
        HttpMethod Method = HttpMethod::Get;
        /** Absolute https:// URL (plain http is refused). */
        std::string Url;
        /** Extra request headers, name -> value. */
        std::map<std::string, std::string> Headers;
        /** Request body (POST). */
        std::string Body;
        /** Whole-request timeout. */
        std::chrono::milliseconds Timeout{30'000};
        /** Responses larger than this are aborted with an IoError (protects memory). */
        std::size_t MaxResponseBytes = 64ull * 1024 * 1024;
        /**
         * Retries for network errors, 429 and 5xx (exponential backoff + jitter). 0 disables.
         * A request that isn't idempotent (see Replay) is retried only when it never left.
         */
        int MaxRetries = 2;
        /** May the request be sent twice? ByMethod makes a POST non-idempotent (ADR-0236). */
        HttpReplay Replay = HttpReplay::ByMethod;
        /**
         * Follow https redirects (up to 5). Off for host-pinned third parties (LRCLIB, plan
         * 8.1.2): a redirect answers as its 3xx status instead of taking the request elsewhere.
         */
        bool bFollowRedirects = true;
        /**
         * Streaming sink (assistant SSE, plan 13.7). When set, a 2xx body goes to it chunk by chunk
         * as it arrives instead of into HttpResponse::Body (MaxResponseBytes still caps the total);
         * a non-2xx body is still collected into Body (capped at 64 KB) so the error can be read.
         * Return false to abort the transfer (Send then returns Cancelled). Called on the sending thread.
         */
        std::function<bool(std::string_view)> OnBodyChunk;
        /**
         * Allow plain `http://` when the host is a **literal loopback IP** (127.0.0.0/8 or [::1]):
         * local model servers (Ollama, LM Studio). Names like "localhost" are refused (a hosts-file
         * or DNS answer could send them elsewhere), the system proxy is bypassed, and redirects
         * are never followed for such a request. Off for everything else in the engine.
         */
        bool bAllowLoopbackHttp = false;
        /** Abort when no byte arrives for this long (0 = only the whole-request Timeout). Whole seconds. */
        std::chrono::milliseconds IdleTimeout{0};
        /** Connect timeout. */
        std::chrono::milliseconds ConnectTimeout{10'000};
    };

    /** @brief A completed HTTP response. */
    struct HttpResponse {
        /** HTTP status code (200, 404, ...). */
        long Status = 0;
        /** Response headers, names lower-cased; repeated headers keep the last value. */
        std::map<std::string, std::string> Headers;
        /** Decoded body (gzip/brotli already removed). */
        std::string Body;
    };

    /**
     * Desktop Chrome UA matching the WebView2/Edge major version installed on dev machines.
     * YouTube serves the full WEB_REMIX experience to it. Bump together with Edge.
     */
    inline constexpr const char* DefaultUserAgent =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/149.0.0.0 Safari/537.36";

    /**
     * @brief Thread-safe HTTPS client over libcurl (Schannel TLS, HTTP/2, gzip/brotli).
     *
     * Every engine network call goes through here: InnerTube, googlevideo, lyrics. Handles
     * are pooled, so connections (and HTTP/2 sessions) stay alive between calls.
     *
     * Security properties (docs/SECURITY.md):
     * - https only. Certificate verification always on, through the Windows certificate store.
     * - curl is built HTTP-only, with no NTLM/Negotiate/Digest auth and no cookie or HSTS
     *   files (see triplets/x64-windows-ytm.cmake). Cookies are sent explicitly as a header.
     * - Logs show method, host and path only. Never query strings or headers, which can
     *   carry signatures and credentials.
     *
     * @note Send() blocks. Call it from TaskPool workers, never the GUI or audio thread.
     * @see RateLimiter (InnerTube callers throttle before calling Send)
     */
    class HttpClient {
    public:
        /**
         * @brief Creates the client and its curl state.
         * @param InUserAgent User-Agent sent on every request.
         */
        explicit HttpClient(std::string InUserAgent);
        ~HttpClient();

        HttpClient(const HttpClient&) = delete;
        HttpClient& operator=(const HttpClient&) = delete;

        /**
         * @brief Performs a request, retrying transient failures.
         *
         * Non-2xx statuses are NOT errors here: the response comes back with its status so
         * callers can map 401/403/404. Only transport failures (DNS, TLS, timeout, size
         * cap, cancellation) return an Error. Up to Request.MaxRetries retries, and for a
         * request that isn't idempotent (IsIdempotent) only after a failure before the
         * connection opened: such a request is never sent twice (ADR-0236).
         * @param Request What to send.
         * @param Token Cancels retries and waits; an in-flight transfer is aborted at the next progress tick.
         */
        Result<HttpResponse> Send(const HttpRequest& Request, const std::stop_token& Token = {});

        /** @brief User-Agent this client sends. */
        const std::string& GetUserAgent() const { return UserAgent; }

        /**
         * @brief Delay before retry attempt N (1-based): exponential from 500ms, capped at 8s, plus up to 30% jitter.
         * @note Public for tests.
         */
        static std::chrono::milliseconds ComputeBackoff(int Attempt, double JitterFraction);

        /**
         * @brief True for `http://127.x.y.z[:port][/...]` and `http://[::1][:port][/...]`: a literal
         *        loopback address, no user info, decimal dotted quad with no leading zeros.
         *
         * Exactly four octets and nothing else: a trailing dot (`127.0.0.1.`) or a fifth label
         * (`127.0.0.1.evil`) makes it a DNS name to curl, not a literal, so it is refused
         * (ADR-0236), as is an empty port (`127.0.0.1:`).
         */
        static bool IsLoopbackHttpUrl(std::string_view Url);

        /** @brief True if Request may be sent twice: its Replay, or its method when Replay is ByMethod. */
        static bool IsIdempotent(const HttpRequest& Request);

        /**
         * @brief Whether one failed attempt may be retried (the attempt count is checked separately).
         * @param bIdempotent IsIdempotent(Request).
         * @param Outcome The attempt's response or transport error.
         * @param bNeverSent True when the connection never opened (DNS or connect failure).
         * @note Public for tests.
         */
        static bool IsRetryable(bool bIdempotent, const Result<HttpResponse>& Outcome, bool bNeverSent);

        /**
         * @brief Turns a WinINet proxy bypass list ("*.corp;10.*;<local>") into a CURLOPT_NOPROXY
         *        list ("" = nothing bypasses the proxy).
         *
         * "*.x" becomes ".x", "a.b.*" becomes a CIDR range, "<local>" becomes the loopback names
         * (WinINet means "no dot in the name", which curl can't express), "*" stays "*". Entries
         * curl can't express (other wildcards, host:port) are dropped, so those hosts keep the
         * proxy (ADR-0238).
         * @note Public for tests.
         */
        static std::string ProxyBypassToNoProxy(std::string_view Bypass);

        /** @brief "GET music.youtube.com/youtubei/v1/browse": the log-safe form of a request. */
        static std::string DescribeForLog(HttpMethod Method, std::string_view Url);

    private:
        /**
         * One attempt with a pooled handle.
         * @param bOutNeverSent Set when the attempt failed before a connection opened (nothing was sent).
         */
        Result<HttpResponse> PerformOnce(const HttpRequest& Request, const std::stop_token& Token, bool& bOutNeverSent);

        /** Takes a pooled curl easy handle, or creates one. */
        void* AcquireHandle();
        /** Returns a handle to the pool for connection reuse. */
        void ReleaseHandle(void* Handle);

        /** User-Agent header value. */
        std::string UserAgent;
        /** System proxy from the Windows settings ("" = direct). Read once at construction. */
        std::string Proxy;
        /** Hosts that skip Proxy (CURLOPT_NOPROXY form), from the Windows bypass list. */
        std::string NoProxy;
        /** Guards HandlePool. */
        std::mutex PoolMutex;
        /** Idle curl easy handles (CURL*), kept for keep-alive and HTTP/2 reuse. */
        std::vector<void*> HandlePool;
    };
} // namespace unsignedhx
