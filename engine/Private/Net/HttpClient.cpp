#include "engine/Public/Net/HttpClient.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <condition_variable>
#include <format>
#include <random>
#include <thread>

#include <curl/curl.h>

#include "engine/Public/Core/LogCategories.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace unsignedhx {

namespace {
    /** curl_global_init must run once, before any other curl call, and isn't thread-safe. */
    void EnsureCurlGlobalInit() {
        static std::once_flag Once;
        std::call_once(Once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    }

    /** Per-transfer state handed to curl callbacks. */
    struct TransferContext {
        HttpResponse* Response = nullptr;
        std::size_t MaxBytes = 0;
        bool bTooLarge = false;
        const std::stop_token* Token = nullptr;
    };

    size_t OnBody(char* Data, size_t Size, size_t Count, void* User) {
        auto* Context = static_cast<TransferContext*>(User);
        const size_t Bytes = Size * Count;
        if (Context->Response->Body.size() + Bytes > Context->MaxBytes) {
            Context->bTooLarge = true;
            return 0; // aborts the transfer with CURLE_WRITE_ERROR
        }
        Context->Response->Body.append(Data, Bytes);
        return Bytes;
    }

    size_t OnHeader(char* Data, size_t Size, size_t Count, void* User) {
        auto* Context = static_cast<TransferContext*>(User);
        const size_t Bytes = Size * Count;
        const std::string_view Line(Data, Bytes);
        if (Line.starts_with("HTTP/")) {
            Context->Response->Headers.clear(); // a new response (after a redirect or 100-continue)
            return Bytes;
        }
        const size_t Colon = Line.find(':');
        if (Colon == std::string_view::npos) {
            return Bytes;
        }
        std::string Name(Line.substr(0, Colon));
        std::ranges::transform(Name, Name.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
        std::string_view Value = Line.substr(Colon + 1);
        while (!Value.empty() && (Value.front() == ' ' || Value.front() == '\t')) {
            Value.remove_prefix(1);
        }
        while (!Value.empty() && (Value.back() == '\r' || Value.back() == '\n' || Value.back() == ' ')) {
            Value.remove_suffix(1);
        }
        Context->Response->Headers[std::move(Name)] = std::string(Value);
        return Bytes;
    }

    int OnProgress(void* User, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        const auto* Context = static_cast<TransferContext*>(User);
        return (Context->Token && Context->Token->stop_requested()) ? 1 : 0; // non-zero aborts
    }

    /** Reads the user's WinINet/IE proxy setting (what Windows Settings > Proxy writes). */
    std::string ReadSystemProxy() {
#ifdef _WIN32
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG Config{};
        std::string Result;
        if (WinHttpGetIEProxyConfigForCurrentUser(&Config)) {
            if (Config.lpszProxy) {
                // Format is "host:port" or "http=host:port;https=host:port".
                std::wstring Proxy(Config.lpszProxy);
                if (const size_t Https = Proxy.find(L"https="); Https != std::wstring::npos) {
                    Proxy = Proxy.substr(Https + 6);
                    Proxy = Proxy.substr(0, Proxy.find(L';'));
                } else if (Proxy.find(L'=') != std::wstring::npos) {
                    Proxy.clear(); // only per-scheme entries for schemes we don't use
                }
                for (const wchar_t Character : Proxy) {
                    if (Character < 0x80) {
                        Result += static_cast<char>(Character);
                    }
                }
            }
            if (Config.lpszAutoConfigUrl) { GlobalFree(Config.lpszAutoConfigUrl); }
            if (Config.lpszProxy) { GlobalFree(Config.lpszProxy); }
            if (Config.lpszProxyBypass) { GlobalFree(Config.lpszProxyBypass); }
        }
        return Result;
#else
        return {};
#endif
    }

    std::string_view MethodName(const HttpMethod Method) {
        switch (Method) {
            case HttpMethod::Get:  return "GET";
            case HttpMethod::Post: return "POST";
            case HttpMethod::Head: return "HEAD";
        }
        return "GET";
    }

    bool IsRetryableStatus(const long Status) {
        return Status == 429 || Status == 500 || Status == 502 || Status == 503 || Status == 504;
    }
} // namespace

HttpClient::HttpClient(std::string InUserAgent) : UserAgent(std::move(InUserAgent)) {
    EnsureCurlGlobalInit();
    Proxy = ReadSystemProxy();
    if (!Proxy.empty()) {
        YTM_LOG(LogNet, Info, "Using system proxy {}", Proxy);
    }
}

HttpClient::~HttpClient() {
    std::scoped_lock Lock(PoolMutex);
    for (void* Handle : HandlePool) {
        curl_easy_cleanup(static_cast<CURL*>(Handle));
    }
}

void* HttpClient::AcquireHandle() {
    {
        std::scoped_lock Lock(PoolMutex);
        if (!HandlePool.empty()) {
            void* Handle = HandlePool.back();
            HandlePool.pop_back();
            return Handle;
        }
    }
    return curl_easy_init();
}

void HttpClient::ReleaseHandle(void* Handle) {
    if (!Handle) {
        return;
    }
    curl_easy_reset(static_cast<CURL*>(Handle)); // clears options, keeps the connection cache
    std::scoped_lock Lock(PoolMutex);
    if (HandlePool.size() < 16) {
        HandlePool.push_back(Handle);
    } else {
        curl_easy_cleanup(static_cast<CURL*>(Handle));
    }
}

std::chrono::milliseconds HttpClient::ComputeBackoff(const int Attempt, const double JitterFraction) {
    const long long Base = std::min<long long>(500LL << std::clamp(Attempt - 1, 0, 10), 8'000);
    const double Jitter = std::clamp(JitterFraction, 0.0, 1.0) * 0.3 * static_cast<double>(Base);
    return std::chrono::milliseconds{Base + static_cast<long long>(Jitter)};
}

std::string HttpClient::DescribeForLog(const HttpMethod Method, const std::string_view Url) {
    // Strip scheme and query: URLs to googlevideo carry signatures, InnerTube URLs can carry keys.
    std::string_view Rest = Url;
    if (const size_t Scheme = Rest.find("://"); Scheme != std::string_view::npos) {
        Rest.remove_prefix(Scheme + 3);
    }
    Rest = Rest.substr(0, Rest.find_first_of("?#"));
    return std::format("{} {}", MethodName(Method), Rest);
}

Result<HttpResponse> HttpClient::Send(const HttpRequest& Request, const std::stop_token& Token) {
    if (!Request.Url.starts_with("https://")) {
        return MakeError(ErrorCode::InvalidArgument, "HttpClient only allows https:// URLs");
    }

    std::mt19937 Random{std::random_device{}()};
    std::uniform_real_distribution<double> JitterDistribution(0.0, 1.0);
    std::mutex SleepMutex;
    std::condition_variable_any SleepCv;

    for (int Attempt = 0;; ++Attempt) {
        Result<HttpResponse> Outcome = PerformOnce(Request, Token);
        const bool bRetryable = Outcome ? IsRetryableStatus(Outcome->Status)
                                        : (Outcome.error().Code == ErrorCode::NetworkUnavailable || Outcome.error().Code == ErrorCode::Timeout);
        if (!bRetryable || Attempt >= Request.MaxRetries || Token.stop_requested()) {
            if (Outcome) {
                YTM_LOG(LogNet, Debug, "{} -> {} ({} bytes)", DescribeForLog(Request.Method, Request.Url), Outcome->Status, Outcome->Body.size());
            } else if (Outcome.error().Code == ErrorCode::Cancelled) {
                // We cancelled it (page closed, track skipped, shutdown): expected, not a warning.
                YTM_LOG(LogNet, Debug, "{} cancelled", DescribeForLog(Request.Method, Request.Url));
            } else {
                YTM_LOG(LogNet, Warning, "{} failed: {}", DescribeForLog(Request.Method, Request.Url), Outcome.error().ToString());
            }
            return Outcome;
        }

        std::chrono::milliseconds Delay = ComputeBackoff(Attempt + 1, JitterDistribution(Random));
        if (Outcome) {
            // Honour Retry-After (seconds) from 429/503, capped so a hostile value can't stall us.
            if (const auto It = Outcome->Headers.find("retry-after"); It != Outcome->Headers.end()) {
                int Seconds = 0;
                if (std::from_chars(It->second.data(), It->second.data() + It->second.size(), Seconds).ec == std::errc{} && Seconds > 0) {
                    Delay = std::max(Delay, std::chrono::milliseconds{std::min(Seconds, 60) * 1000});
                }
            }
        }
        YTM_LOG(LogNet, Info, "{} retry {} in {}ms ({})", DescribeForLog(Request.Method, Request.Url), Attempt + 1, Delay.count(),
                Outcome ? std::format("HTTP {}", Outcome->Status) : Outcome.error().ToString());

        std::unique_lock Lock(SleepMutex);
        SleepCv.wait_for(Lock, Token, Delay, [] { return false; });
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "request cancelled");
        }
    }
}

Result<HttpResponse> HttpClient::PerformOnce(const HttpRequest& Request, const std::stop_token& Token) {
    CURL* Curl = static_cast<CURL*>(AcquireHandle());
    if (!Curl) {
        return MakeError(ErrorCode::Unknown, "curl_easy_init failed");
    }

    HttpResponse Response;
    TransferContext Context{&Response, Request.MaxResponseBytes, false, &Token};
    curl_slist* HeaderList = nullptr;
    for (const auto& [Name, Value] : Request.Headers) {
        HeaderList = curl_slist_append(HeaderList, std::format("{}: {}", Name, Value).c_str());
    }

    curl_easy_setopt(Curl, CURLOPT_URL, Request.Url.c_str());
    curl_easy_setopt(Curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(Curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(Curl, CURLOPT_FOLLOWLOCATION, Request.bFollowRedirects ? 1L : 0L);
    curl_easy_setopt(Curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(Curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(Curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(Curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(Curl, CURLOPT_ACCEPT_ENCODING, ""); // every encoding curl supports (gzip, br)
    curl_easy_setopt(Curl, CURLOPT_USERAGENT, UserAgent.c_str());
    curl_easy_setopt(Curl, CURLOPT_HTTPHEADER, HeaderList);
    curl_easy_setopt(Curl, CURLOPT_TIMEOUT_MS, static_cast<long>(Request.Timeout.count()));
    curl_easy_setopt(Curl, CURLOPT_CONNECTTIMEOUT_MS, 10'000L);
    curl_easy_setopt(Curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(Curl, CURLOPT_WRITEFUNCTION, &OnBody);
    curl_easy_setopt(Curl, CURLOPT_WRITEDATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_HEADERFUNCTION, &OnHeader);
    curl_easy_setopt(Curl, CURLOPT_HEADERDATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_XFERINFOFUNCTION, &OnProgress);
    curl_easy_setopt(Curl, CURLOPT_XFERINFODATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_NOPROGRESS, 0L);
    if (!Proxy.empty()) {
        curl_easy_setopt(Curl, CURLOPT_PROXY, Proxy.c_str());
    }
    switch (Request.Method) {
        case HttpMethod::Get:
            curl_easy_setopt(Curl, CURLOPT_HTTPGET, 1L);
            break;
        case HttpMethod::Post:
            curl_easy_setopt(Curl, CURLOPT_POST, 1L);
            curl_easy_setopt(Curl, CURLOPT_POSTFIELDS, Request.Body.c_str());
            curl_easy_setopt(Curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(Request.Body.size()));
            break;
        case HttpMethod::Head:
            curl_easy_setopt(Curl, CURLOPT_NOBODY, 1L);
            break;
    }

    const CURLcode Code = curl_easy_perform(Curl);
    curl_easy_getinfo(Curl, CURLINFO_RESPONSE_CODE, &Response.Status);
    curl_slist_free_all(HeaderList);
    ReleaseHandle(Curl);

    if (Code == CURLE_OK) {
        return Response;
    }
    if (Context.bTooLarge) {
        return MakeError(ErrorCode::IoError, std::format("response exceeded {} bytes", Request.MaxResponseBytes));
    }
    switch (Code) {
        case CURLE_ABORTED_BY_CALLBACK:
            return MakeError(ErrorCode::Cancelled, "request cancelled");
        case CURLE_OPERATION_TIMEDOUT:
            return MakeError(ErrorCode::Timeout, curl_easy_strerror(Code));
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_COULDNT_CONNECT:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
        case CURLE_GOT_NOTHING:
        case CURLE_HTTP2:
        case CURLE_HTTP2_STREAM:
        case CURLE_PARTIAL_FILE:
            return MakeError(ErrorCode::NetworkUnavailable, curl_easy_strerror(Code));
        default:
            return MakeError(ErrorCode::HttpError, curl_easy_strerror(Code));
    }
}

} // namespace unsignedhx
