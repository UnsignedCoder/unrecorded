#include "engine/Public/InnerTube/InnerTubeClient.h"

#include <chrono>
#include <format>

#include "engine/Public/Auth/SapisidHash.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {

namespace {
    constexpr std::string_view Origin = "https://music.youtube.com";

    std::int64_t NowUnix() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    int LocalUtcOffsetMinutes() {
        const auto Now = std::chrono::system_clock::now();
        const auto* Zone = std::chrono::current_zone();
        return static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(Zone->get_info(Now).offset).count());
    }
} // namespace

InnerTubeClient::InnerTubeClient(HttpClient& InHttp, ContextBootstrap& InBootstrap) : Http(InHttp), Bootstrap(InBootstrap) {}

void InnerTubeClient::SetCookies(CookieJar Jar) {
    {
        std::scoped_lock Lock(CookieMutex);
        Cookies = std::move(Jar);
    }
    Bootstrap.Invalidate();
}

bool InnerTubeClient::AcquireSlot(const std::stop_token& Token) {
    if (!Limiter.Acquire(Token)) {
        return false;
    }
    RequestCount.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::uint64_t InnerTubeClient::GetRequestCount() const { return RequestCount.load(std::memory_order_relaxed); }

bool InnerTubeClient::HasSession() const {
    std::scoped_lock Lock(CookieMutex);
    return Cookies.HasSignedInSession();
}

Result<InnerTubeConfig> InnerTubeClient::GetConfig(const bool bForceRefresh) {
    CookieJar Snapshot;
    {
        std::scoped_lock Lock(CookieMutex);
        Snapshot = Cookies;
    }
    return Bootstrap.Get(Snapshot.IsEmpty() ? nullptr : &Snapshot, bForceRefresh);
}

nlohmann::json InnerTubeClient::BuildContext(const InnerTubeConfig& Config, const std::string_view UserAgent) {
    nlohmann::json Client = {
        {"clientName", Config.ClientName},
        {"clientVersion", Config.ClientVersion},
        {"hl", Config.Hl},
        {"gl", Config.Gl},
        {"platform", "DESKTOP"},
        {"userAgent", UserAgent},
        {"osName", "Windows"},
        {"osVersion", "10.0"},
        {"utcOffsetMinutes", LocalUtcOffsetMinutes()},
    };
    if (!Config.VisitorData.empty()) {
        Client["visitorData"] = Config.VisitorData;
    }
    return {
        {"client", std::move(Client)},
        {"user", {{"lockedSafetyMode", false}}},
        {"request", {{"useSsl", true}, {"internalExperimentFlags", nlohmann::json::array()}}},
    };
}

ErrorCode InnerTubeClient::MapStatus(const long Status, const std::string_view Body) {
    if (Status >= 200 && Status < 300) {
        return ErrorCode::None;
    }
    switch (Status) {
        case 401:
            return ErrorCode::AuthExpired;
        case 403:
            // Google's anti-automation responses mention these; anything else is a plain permission error.
            return (Body.find("unusual traffic") != std::string_view::npos || Body.find("captcha") != std::string_view::npos ||
                    Body.find("CAPTCHA") != std::string_view::npos)
                ? ErrorCode::BotCheck
                : ErrorCode::Forbidden;
        case 404:
            return ErrorCode::NotFound;
        case 429:
            return ErrorCode::RateLimited;
        default:
            return ErrorCode::HttpError;
    }
}

Result<nlohmann::json> InnerTubeClient::Post(const std::string_view Endpoint, nlohmann::json Body, const std::stop_token& Token) {
    if (!AcquireSlot(Token)) {
        return MakeError(ErrorCode::Cancelled, "cancelled while rate-limited");
    }
    Result<InnerTubeConfig> Config = GetConfig();
    if (!Config) {
        return std::unexpected(Config.error());
    }

    Result<nlohmann::json> Outcome = PostOnce(Endpoint, Body, *Config, Token);
    if (!Outcome && Outcome.error().Code == ErrorCode::AuthExpired) {
        // A rotated clientVersion/visitorData can surface as 401: refresh once, then retry.
        YTM_LOG(LogInnerTube, Info, "{} returned 401; refreshing context and retrying once", Endpoint);
        Config = GetConfig(/*bForceRefresh*/ true);
        if (Config && AcquireSlot(Token)) {
            Outcome = PostOnce(Endpoint, Body, *Config, Token);
        }
    }
    return Outcome;
}

bool InnerTubeClient::IsAllowedStatsUrl(const std::string_view Url) {
    for (const std::string_view Prefix : {"https://s.youtube.com/api/stats/", "https://music.youtube.com/api/stats/", "https://www.youtube.com/api/stats/"}) {
        if (Url.starts_with(Prefix)) {
            // Nothing that could change where the request goes or what it means.
            return Url.find_first_of("\\@ \r\n\t#") == std::string_view::npos && Url.size() <= 8192;
        }
    }
    return false;
}

Result<void> InnerTubeClient::SendStatsPing(const std::string& Url, const std::stop_token& Token) {
    if (!IsAllowedStatsUrl(Url)) {
        YTM_LOG(LogInnerTube, Warning, "Refusing a stats ping to a non-YouTube stats URL");
        return MakeError(ErrorCode::InvalidArgument, "not a YouTube stats URL");
    }
    HttpRequest Request;
    Request.Url = Url;
    Request.Timeout = std::chrono::seconds(15);
    Request.MaxResponseBytes = 64 * 1024;
    Request.MaxRetries = 0; // a lost ping is fine; a duplicated one double-counts
    Request.Headers["Origin"] = std::string(Origin);
    Request.Headers["Referer"] = "https://music.youtube.com/";
    {
        std::scoped_lock Lock(CookieMutex);
        if (!Cookies.HasSignedInSession()) {
            return MakeError(ErrorCode::NotSignedIn, "stats pings are only sent for a signed-in account");
        }
        Request.Headers["Cookie"] = Cookies.ToHeader();
    }
    if (!AcquireSlot(Token)) {
        return MakeError(ErrorCode::Cancelled, "cancelled while rate-limited");
    }
    Result<HttpResponse> Response = Http.Send(Request, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (Response->Status < 200 || Response->Status >= 300) {
        return MakeError(ErrorCode::HttpError, "stats ping rejected", static_cast<int>(Response->Status));
    }
    return {};
}

Result<nlohmann::json> InnerTubeClient::PostAs(const ClientProfile& Profile, const std::string_view Endpoint, nlohmann::json Body,
                                               const std::stop_token& Token) {
    if (!AcquireSlot(Token)) {
        return MakeError(ErrorCode::Cancelled, "cancelled while rate-limited");
    }
    Result<InnerTubeConfig> Config = GetConfig();
    if (!Config) {
        return std::unexpected(Config.error());
    }
    nlohmann::json ClientFields = {
        {"clientName", Profile.ClientName}, {"clientVersion", Profile.ClientVersion}, {"hl", Config->Hl},
        {"gl", Config->Gl},                 {"userAgent", Profile.UserAgent},         {"utcOffsetMinutes", LocalUtcOffsetMinutes()},
    };
    ClientFields.update(Profile.ExtraClientFields);
    if (!Config->VisitorData.empty()) {
        ClientFields["visitorData"] = Config->VisitorData;
    }
    nlohmann::json Payload = Body.is_object() ? std::move(Body) : nlohmann::json::object();
    Payload["context"] = {{"client", std::move(ClientFields)}, {"user", {{"lockedSafetyMode", false}}}};

    HttpRequest Request;
    Request.Method = HttpMethod::Post;
    Request.Url = std::format("https://{}/youtubei/v1/{}?prettyPrint=false", Profile.Host, Endpoint);
    Request.Body = Payload.dump();
    Request.Headers["Content-Type"] = "application/json";
    Request.Headers["User-Agent"] = Profile.UserAgent;
    Request.Headers["X-Youtube-Client-Name"] = std::to_string(Profile.ClientNameId);
    Request.Headers["X-Youtube-Client-Version"] = Profile.ClientVersion;
    if (!Config->VisitorData.empty()) {
        Request.Headers["X-Goog-Visitor-Id"] = Config->VisitorData;
    }
    if (Profile.bSupportsCookies) {
        std::scoped_lock Lock(CookieMutex);
        if (Cookies.HasSignedInSession()) {
            const std::string ProfileOrigin = "https://" + Profile.Host;
            Request.Headers["Cookie"] = Cookies.ToHeader();
            Request.Headers["Authorization"] = SapisidHash::BuildAuthorization(Cookies, ProfileOrigin, NowUnix());
            Request.Headers["X-Goog-AuthUser"] = Config->SessionIndex;
        }
    }

    Result<HttpResponse> Response = Http.Send(Request, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (const ErrorCode Code = MapStatus(Response->Status, Response->Body); Code != ErrorCode::None) {
        YTM_LOG(LogInnerTube, Warning, "{} as {} failed with HTTP {} ({})", Endpoint, Profile.ClientName, Response->Status, ErrorCodeToString(Code));
        return MakeError(Code, std::format("InnerTube {} ({}) failed", Endpoint, Profile.ClientName), static_cast<int>(Response->Status));
    }
    return ParseJson(Response->Body);
}

Result<nlohmann::json> InnerTubeClient::PostOnce(const std::string_view Endpoint, const nlohmann::json& Body, const InnerTubeConfig& Config,
                                                 const std::stop_token& Token) {
    nlohmann::json Payload = Body.is_object() ? Body : nlohmann::json::object();
    Payload["context"] = BuildContext(Config, Http.GetUserAgent());

    HttpRequest Request;
    Request.Method = HttpMethod::Post;
    Request.Url = std::format("https://music.youtube.com/youtubei/v1/{}?prettyPrint=false", Endpoint);
    Request.Body = Payload.dump();
    Request.Headers["Content-Type"] = "application/json";
    Request.Headers["Origin"] = std::string(Origin);
    Request.Headers["X-Origin"] = std::string(Origin);
    Request.Headers["Referer"] = "https://music.youtube.com/";
    Request.Headers["X-Youtube-Client-Name"] = std::to_string(Config.ClientNameId);
    Request.Headers["X-Youtube-Client-Version"] = Config.ClientVersion;
    if (!Config.VisitorData.empty()) {
        Request.Headers["X-Goog-Visitor-Id"] = Config.VisitorData;
    }
    {
        std::scoped_lock Lock(CookieMutex);
        if (Cookies.HasSignedInSession()) {
            Request.Headers["Cookie"] = Cookies.ToHeader();
            Request.Headers["Authorization"] = SapisidHash::BuildAuthorization(Cookies, Origin, NowUnix());
            Request.Headers["X-Goog-AuthUser"] = Config.SessionIndex;
            Request.Headers["X-Youtube-Bootstrap-Logged-In"] = "true";
        } else {
            Request.Headers["Cookie"] = "SOCS=CAI"; // reject-all consent (see ContextBootstrap)
        }
    }

    Result<HttpResponse> Response = Http.Send(Request, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (const ErrorCode Code = MapStatus(Response->Status, Response->Body); Code != ErrorCode::None) {
        YTM_LOG(LogInnerTube, Warning, "{} failed with HTTP {} ({})", Endpoint, Response->Status, ErrorCodeToString(Code));
        return MakeError(Code, std::format("InnerTube {} failed", Endpoint), static_cast<int>(Response->Status));
    }

    Result<nlohmann::json> Json = ParseJson(Response->Body);
    if (!Json) {
        YTM_LOG(LogParserDrift, Error, "{} returned unparseable JSON: {}", Endpoint, Json.error().ToString());
        return Json;
    }
    YTM_LOG(LogInnerTube, Debug, "{} ok ({} bytes)", Endpoint, Response->Body.size());
    return Json;
}

} // namespace unsignedhx
