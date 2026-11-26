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
    };

    /**
     * @brief One HTTP request.
     *
     * Header names are case-insensitive on the wire; keep them in canonical case here.
     */
    struct HttpRequest {
        /** GET, POST or HEAD. */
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
        /** Retries for network errors, 429 and 5xx (exponential backoff + jitter). 0 disables. */
        int MaxRetries = 2;
        /**
         * Follow https redirects (up to 5). Off for host-pinned third parties (LRCLIB, plan
         * 8.1.2): a redirect answers as its 3xx status instead of taking the request elsewhere.
         */
        bool bFollowRedirects = true;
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
         * cap, cancellation) return an Error.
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

        /** @brief "GET music.youtube.com/youtubei/v1/browse": the log-safe form of a request. */
        static std::string DescribeForLog(HttpMethod Method, std::string_view Url);

    private:
        /** One attempt with a pooled handle. */
        Result<HttpResponse> PerformOnce(const HttpRequest& Request, const std::stop_token& Token);

        /** Takes a pooled curl easy handle, or creates one. */
        void* AcquireHandle();
        /** Returns a handle to the pool for connection reuse. */
        void ReleaseHandle(void* Handle);

        /** User-Agent header value. */
        std::string UserAgent;
        /** System proxy from the Windows settings ("" = direct). Read once at construction. */
        std::string Proxy;
        /** Guards HandlePool. */
        std::mutex PoolMutex;
        /** Idle curl easy handles (CURL*), kept for keep-alive and HTTP/2 reuse. */
        std::vector<void*> HandlePool;
    };
} // namespace unsignedhx
