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
#include "engine/Public/Net/PlatformNetConfig.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace unsignedhx {

namespace {
    /**
     * curl_global_init must run before any other curl call. It is thread-safe on most platforms
     * since curl 7.84.0, but call_once keeps it to one call whatever the build.
     */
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
        /** Streaming sink (null = collect the body). */
        const std::function<bool(std::string_view)>* Sink = nullptr;
        /** The transfer's handle (to read the status before streaming). */
        CURL* Handle = nullptr;
        /** Bytes streamed to Sink. */
        std::size_t Streamed = 0;
        /** The sink asked to stop. */
        bool bSinkStopped = false;
        /** The sink (or a body append) threw: the transfer was aborted, never unwound through curl. */
        bool bCallbackThrew = false;
        /** What it threw, for the error. */
        std::string CallbackError;
    };

    size_t OnBodyUnguarded(char* Data, size_t Size, size_t Count, TransferContext* Context) {
        const size_t Bytes = Size * Count;
        if (Context->Sink && *Context->Sink) {
            long Status = 0;
            curl_easy_getinfo(Context->Handle, CURLINFO_RESPONSE_CODE, &Status);
            if (Status >= 200 && Status < 300) {
                if (Context->Streamed + Bytes > Context->MaxBytes) {
                    Context->bTooLarge = true;
                    return 0;
                }
                Context->Streamed += Bytes;
                if (!(*Context->Sink)(std::string_view(Data, Bytes))) {
                    Context->bSinkStopped = true;
                    return 0;
                }
                return Bytes;
            }
            // An error body is small JSON: keep up to 64 KB of it for the caller.
            const size_t Keep = std::min<size_t>(Bytes, 64 * 1024 - std::min<size_t>(Context->Response->Body.size(), 64 * 1024));
            Context->Response->Body.append(Data, Keep);
            return Bytes;
        }
        if (Context->Response->Body.size() + Bytes > Context->MaxBytes) {
            Context->bTooLarge = true;
            return 0; // aborts the transfer with CURLE_WRITE_ERROR
        }
        Context->Response->Body.append(Data, Bytes);
        return Bytes;
    }

    /**
     * curl's write callback. Nothing may unwind through libcurl's C frames (undefined
     * behaviour), so an exception from the caller's sink or an allocation becomes an aborted
     * transfer and an error from Perform.
     */
    size_t OnBody(char* Data, size_t Size, size_t Count, void* User) noexcept {
        auto* Context = static_cast<TransferContext*>(User);
        try {
            return OnBodyUnguarded(Data, Size, Count, Context);
        } catch (const std::exception& Error) {
            Context->CallbackError = Error.what();
        } catch (...) {
            Context->CallbackError = "unknown exception";
        }
        Context->bCallbackThrew = true;
        return 0; // aborts the transfer with CURLE_WRITE_ERROR
    }

    /** Dotted-quad component: 0..255, decimal, no leading zero (so "0177" isn't read as octal by anyone). */
    bool ParseOctet(std::string_view Text, int& Out) {
        if (Text.empty() || Text.size() > 3 || (Text.size() > 1 && Text.front() == '0')) {
            return false;
        }
        int Value = 0;
        for (const char C : Text) {
            if (C < '0' || C > '9') {
                return false;
            }
            Value = Value * 10 + (C - '0');
        }
        Out = Value;
        return Value <= 255;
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

    /** Keeps the ASCII characters of a wide string (proxy settings are host names and ports). */
    std::string AsciiOnly(const wchar_t* Text) {
        std::string Out;
        for (; Text && *Text; ++Text) {
            if (*Text < 0x80) {
                Out += static_cast<char>(*Text);
            }
        }
        return Out;
    }

    /** The system proxy and the hosts that skip it. */
    struct SystemProxy {
        std::string Proxy;
        std::string Bypass;
    };

    /**
     * Reads the user's WinINet/IE proxy setting (what Windows Settings > Proxy writes) and its
     * bypass list. A PAC script (lpszAutoConfigUrl) is not evaluated: see ADR-0238.
     */
    SystemProxy ReadSystemProxy() {
#ifdef _WIN32
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG Config{};
        SystemProxy Result;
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
                Result.Proxy = AsciiOnly(Proxy.c_str());
            }
            Result.Bypass = AsciiOnly(Config.lpszProxyBypass);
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
            case HttpMethod::Put:  return "PUT";
            case HttpMethod::Delete: return "DELETE";
        }
        return "GET";
    }

    bool IsRetryableStatus(const long Status) {
        return Status == 429 || Status == 500 || Status == 502 || Status == 503 || Status == 504;
    }

    /** curl failed before a connection was open: no byte of the request can have reached the server. */
    bool FailedBeforeConnect(const CURLcode Code) {
        return Code == CURLE_COULDNT_RESOLVE_HOST || Code == CURLE_COULDNT_RESOLVE_PROXY || Code == CURLE_COULDNT_CONNECT;
    }
} // namespace

std::string HttpClient::ProxyBypassToNoProxy(const std::string_view Bypass) {
    const auto IsOctet = [](const std::string_view Label) {
        int Value = -1;
        const auto [End, Error] = std::from_chars(Label.data(), Label.data() + Label.size(), Value);
        return !Label.empty() && Label.size() <= 3 && Error == std::errc{} && End == Label.data() + Label.size() && Value <= 255;
    };
    const auto IsHostChar = [](const char C) {
        return std::isalnum(static_cast<unsigned char>(C)) || C == '.' || C == '-' || C == '_' || C == ':';
    };
    std::vector<std::string> Hosts;
    const auto Add = [&Hosts](std::string Host) {
        if (std::ranges::find(Hosts, Host) == Hosts.end()) {
            Hosts.push_back(std::move(Host));
        }
    };
    size_t Position = 0;
    while (Position < Bypass.size()) {
        // WinINet separates entries with ';' (and tolerates spaces and commas).
        const size_t End = Bypass.find_first_of("; \t\r\n,", Position);
        std::string_view Entry = Bypass.substr(Position, End == std::string_view::npos ? std::string_view::npos : End - Position);
        Position = End == std::string_view::npos ? Bypass.size() : End + 1;
        if (Entry.empty()) {
            continue;
        }
        if (const size_t Scheme = Entry.find("://"); Scheme != std::string_view::npos) {
            Entry.remove_prefix(Scheme + 3);
        }
        if (Entry == "*") {
            return "*";
        }
        if (Entry == "<local>") {
            // WinINet: any name without a dot. curl can't express that; loopback is the safe subset.
            Add("localhost");
            Add("127.0.0.1");
            Add("::1");
            continue;
        }
        if (Entry.size() > 2 && Entry.starts_with("*.") && Entry.substr(2).find('*') == std::string_view::npos) {
            Entry.remove_prefix(1); // "*.corp.example" -> ".corp.example": curl's domain match
        } else if (Entry.ends_with(".*") && Entry.find('*') == Entry.size() - 1) {
            // "10.*" / "192.168.*" / "10.1.2.*" -> CIDR, which curl matches since 7.86.0.
            std::string_view Prefix = Entry.substr(0, Entry.size() - 2);
            std::string Network;
            int Octets = 0;
            bool bValid = true;
            while (bValid && !Prefix.empty()) {
                const size_t Dot = Prefix.find('.');
                const std::string_view Label = Prefix.substr(0, Dot);
                bValid = IsOctet(Label) && ++Octets <= 3;
                Network += std::string(Label) + ".";
                Prefix = Dot == std::string_view::npos ? std::string_view{} : Prefix.substr(Dot + 1);
            }
            if (bValid && Octets > 0) {
                for (int Pad = Octets; Pad < 4; ++Pad) {
                    Network += "0.";
                }
                Network.pop_back();
                Add(std::format("{}/{}", Network, Octets * 8));
            }
            continue;
        }
        // Any other wildcard has no curl equivalent: leaving it out keeps that host on the proxy.
        if (Entry.find('*') != std::string_view::npos || !std::ranges::all_of(Entry, IsHostChar)) {
            continue;
        }
        // "host:port" has no curl form either; an IPv6 literal (two or more colons) is kept.
        if (std::ranges::count(Entry, ':') == 1) {
            continue;
        }
        Add(std::string(Entry));
    }
    std::string Out;
    for (const std::string& Host : Hosts) {
        Out += Out.empty() ? Host : "," + Host;
    }
    return Out;
}

HttpClient::HttpClient(std::string InUserAgent) : UserAgent(std::move(InUserAgent)) {
    EnsureCurlGlobalInit();
    SystemProxy System = ReadSystemProxy();
    Proxy = std::move(System.Proxy);
    if (!Proxy.empty()) {
        NoProxy = ProxyBypassToNoProxy(System.Bypass);
        YTM_LOG(LogNet, Info, "Using system proxy {} (bypass: {})", Proxy, NoProxy.empty() ? "none" : NoProxy);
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

bool HttpClient::IsLoopbackHttpUrl(const std::string_view Url) {
    if (!Url.starts_with("http://")) {
        return false;
    }
    std::string_view Rest = Url.substr(7);
    const std::size_t AuthorityEnd = Rest.find_first_of("/?#");
    const std::string_view Authority = Rest.substr(0, AuthorityEnd);
    if (Authority.find('@') != std::string_view::npos || Authority.empty()) {
        return false; // user info hides the real host from a reader
    }
    std::string_view Host = Authority;
    std::string_view Port;
    if (Authority.front() == '[') {
        const std::size_t Close = Authority.find(']');
        if (Close == std::string_view::npos) {
            return false;
        }
        Host = Authority.substr(0, Close + 1);
        const std::string_view After = Authority.substr(Close + 1);
        if (!After.empty()) {
            if (After.front() != ':') {
                return false;
            }
            Port = After.substr(1);
            if (Port.empty()) {
                return false;
            }
        }
        if (Host != "[::1]") {
            return false;
        }
    } else {
        bool bHasPort = false;
        if (const std::size_t Colon = Authority.find(':'); Colon != std::string_view::npos) {
            Host = Authority.substr(0, Colon);
            Port = Authority.substr(Colon + 1);
            bHasPort = true;
        }
        if (bHasPort && Port.empty()) {
            return false; // "127.0.0.1:" is not a literal anyone writes on purpose
        }
        // Exactly four dot-separated octets: "127.0.0.1." (trailing dot) is a DNS name to curl,
        // which resolves it and would skip the proxy for whatever it resolves to (ADR-0236).
        int Octets[4] = {};
        int Index = 0;
        std::string_view Remaining = Host;
        while (true) {
            const std::size_t Dot = Remaining.find('.');
            if (Index == 4 || !ParseOctet(Remaining.substr(0, Dot), Octets[Index])) {
                return false;
            }
            ++Index;
            if (Dot == std::string_view::npos) {
                break;
            }
            Remaining.remove_prefix(Dot + 1); // an empty part after a trailing dot fails ParseOctet next round
        }
        if (Index != 4 || Octets[0] != 127) {
            return false;
        }
    }
    if (!Port.empty()) {
        if (Port.size() > 5 || !std::ranges::all_of(Port, [](const char C) { return C >= '0' && C <= '9'; })) {
            return false;
        }
        int Value = 0;
        std::from_chars(Port.data(), Port.data() + Port.size(), Value);
        if (Value < 1 || Value > 65535) {
            return false;
        }
    }
    return true;
}

bool HttpClient::IsIdempotent(const HttpRequest& Request) {
    switch (Request.Replay) {
        case HttpReplay::Idempotent:    return true;
        case HttpReplay::NotIdempotent: return false;
        case HttpReplay::ByMethod:      break;
    }
    return Request.Method != HttpMethod::Post;
}

bool HttpClient::IsRetryable(const bool bIdempotent, const Result<HttpResponse>& Outcome, const bool bNeverSent) {
    if (!bIdempotent) {
        // The server may have acted on it: a retry would repeat the change (ADR-0236).
        return !Outcome && bNeverSent && Outcome.error().Code == ErrorCode::NetworkUnavailable;
    }
    return Outcome ? IsRetryableStatus(Outcome->Status)
                   : (Outcome.error().Code == ErrorCode::NetworkUnavailable || Outcome.error().Code == ErrorCode::Timeout);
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
    const bool bLoopbackHttp = Request.bAllowLoopbackHttp && IsLoopbackHttpUrl(Request.Url);
    if (!Request.Url.starts_with("https://") && !bLoopbackHttp) {
        return MakeError(ErrorCode::InvalidArgument, "HttpClient only allows https:// URLs (or http:// to a literal loopback IP when asked)");
    }

    std::mt19937 Random{std::random_device{}()};
    std::uniform_real_distribution<double> JitterDistribution(0.0, 1.0);
    std::mutex SleepMutex;
    std::condition_variable_any SleepCv;

    const bool bIdempotent = IsIdempotent(Request);
    for (int Attempt = 0;; ++Attempt) {
        bool bNeverSent = false;
        Result<HttpResponse> Outcome = PerformOnce(Request, Token, bNeverSent);
        const bool bRetryable = IsRetryable(bIdempotent, Outcome, bNeverSent);
        // A streamed body may already have reached its consumer: never replay it (the assistant
        // handles 429/529 itself, honouring retry-after).
        const int MaxRetries = Request.OnBodyChunk ? 0 : Request.MaxRetries;
        if (!bRetryable || Attempt >= MaxRetries || Token.stop_requested()) {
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

Result<HttpResponse> HttpClient::PerformOnce(const HttpRequest& Request, const std::stop_token& Token, bool& bOutNeverSent) {
    bOutNeverSent = false;
    CURL* Curl = static_cast<CURL*>(AcquireHandle());
    if (!Curl) {
        return MakeError(ErrorCode::Unknown, "curl_easy_init failed");
    }

    HttpResponse Response;
    TransferContext Context{&Response, Request.MaxResponseBytes, false, &Token};
    Context.Sink = Request.OnBodyChunk ? &Request.OnBodyChunk : nullptr;
    Context.Handle = Curl;
    const bool bLoopbackHttp = Request.bAllowLoopbackHttp && IsLoopbackHttpUrl(Request.Url);
    curl_slist* HeaderList = nullptr;
    for (const auto& [Name, Value] : Request.Headers) {
        // Through a temporary: on failure curl returns null and the list so far must not be
        // lost (leaked, and the request sent without its earlier headers, e.g. Cookie).
        curl_slist* const Appended = curl_slist_append(HeaderList, std::format("{}: {}", Name, Value).c_str());
        if (!Appended) {
            curl_slist_free_all(HeaderList);
            ReleaseHandle(Curl);
            bOutNeverSent = true;
            return MakeError(ErrorCode::Unknown, "out of memory building the request headers");
        }
        HeaderList = Appended;
    }

    curl_easy_setopt(Curl, CURLOPT_URL, Request.Url.c_str());
    // Plain http only for a literal loopback IP, and then never redirected or proxied.
    curl_easy_setopt(Curl, CURLOPT_PROTOCOLS_STR, bLoopbackHttp ? "http" : "https");
    curl_easy_setopt(Curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(Curl, CURLOPT_FOLLOWLOCATION, (Request.bFollowRedirects && !bLoopbackHttp) ? 1L : 0L);
    curl_easy_setopt(Curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(Curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(Curl, CURLOPT_SSL_VERIFYHOST, 2L);
    // Android (ADR-0288): OpenSSL has no system store, so the trust anchors are the platform's
    // system roots handed over as one PEM blob; no CA file or directory is consulted besides it.
    if (const std::shared_ptr<const std::string> CaPem = PlatformNetConfig::GetCaBundlePem()) {
        curl_blob Blob{const_cast<char*>(CaPem->data()), CaPem->size(), CURL_BLOB_COPY};
        curl_easy_setopt(Curl, CURLOPT_CAINFO_BLOB, &Blob);
        curl_easy_setopt(Curl, CURLOPT_CAINFO, nullptr);
        curl_easy_setopt(Curl, CURLOPT_CAPATH, nullptr);
    }
    curl_easy_setopt(Curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(Curl, CURLOPT_ACCEPT_ENCODING, ""); // every encoding curl supports (gzip, br)
    curl_easy_setopt(Curl, CURLOPT_USERAGENT, UserAgent.c_str());
    curl_easy_setopt(Curl, CURLOPT_HTTPHEADER, HeaderList);
    curl_easy_setopt(Curl, CURLOPT_TIMEOUT_MS, static_cast<long>(Request.Timeout.count()));
    curl_easy_setopt(Curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(Request.ConnectTimeout.count()));
    if (Request.IdleTimeout.count() > 0) {
        // "Below 1 byte/s for N seconds" is curl's idle timeout.
        curl_easy_setopt(Curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(Curl, CURLOPT_LOW_SPEED_TIME, std::max(1L, static_cast<long>(Request.IdleTimeout.count() / 1000)));
    }
    curl_easy_setopt(Curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(Curl, CURLOPT_WRITEFUNCTION, &OnBody);
    curl_easy_setopt(Curl, CURLOPT_WRITEDATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_HEADERFUNCTION, &OnHeader);
    curl_easy_setopt(Curl, CURLOPT_HEADERDATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_XFERINFOFUNCTION, &OnProgress);
    curl_easy_setopt(Curl, CURLOPT_XFERINFODATA, &Context);
    curl_easy_setopt(Curl, CURLOPT_NOPROGRESS, 0L);
    const std::optional<PlatformProxy> PlatformOverride = bLoopbackHttp ? std::nullopt : PlatformNetConfig::GetProxy();
    if (bLoopbackHttp) {
        curl_easy_setopt(Curl, CURLOPT_NOPROXY, "*"); // a local model server never goes through a proxy
    } else if (PlatformOverride && !PlatformOverride->Proxy.empty()) {
        // Android's default proxy (ConnectivityManager, ADR-0288), current at this request.
        curl_easy_setopt(Curl, CURLOPT_PROXY, PlatformOverride->Proxy.c_str());
        curl_easy_setopt(Curl, CURLOPT_NOPROXY, PlatformOverride->NoProxy.c_str());
    } else if (!Proxy.empty()) {
        curl_easy_setopt(Curl, CURLOPT_PROXY, Proxy.c_str());
        // Set even when empty: a pooled handle must not keep an old list, and "" means none.
        curl_easy_setopt(Curl, CURLOPT_NOPROXY, NoProxy.c_str());
    }
    // Handles are reused: clear a custom verb a previous PUT/DELETE left behind.
    curl_easy_setopt(Curl, CURLOPT_CUSTOMREQUEST, nullptr);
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
        case HttpMethod::Put:
        case HttpMethod::Delete:
            // POST with the verb replaced: libcurl sends the body (possibly empty) with a Content-Length.
            curl_easy_setopt(Curl, CURLOPT_POST, 1L);
            curl_easy_setopt(Curl, CURLOPT_POSTFIELDS, Request.Body.c_str());
            curl_easy_setopt(Curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(Request.Body.size()));
            curl_easy_setopt(Curl, CURLOPT_CUSTOMREQUEST, Request.Method == HttpMethod::Put ? "PUT" : "DELETE");
            break;
    }

    const CURLcode Code = curl_easy_perform(Curl);
    curl_easy_getinfo(Curl, CURLINFO_RESPONSE_CODE, &Response.Status);
    curl_slist_free_all(HeaderList);
    ReleaseHandle(Curl);

    if (Code == CURLE_OK) {
        return Response;
    }
    bOutNeverSent = FailedBeforeConnect(Code);
    if (Context.bTooLarge) {
        return MakeError(ErrorCode::IoError, std::format("response exceeded {} bytes", Request.MaxResponseBytes));
    }
    if (Context.bSinkStopped) {
        return MakeError(ErrorCode::Cancelled, "stream stopped by its consumer");
    }
    if (Context.bCallbackThrew) {
        return MakeError(ErrorCode::IoError, "response handler failed: " + Context.CallbackError);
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
