#include "engine/Public/InnerTube/ContextBootstrap.h"

#include <cstdint>
#include <format>
#include <fstream>
#include <limits>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {

namespace {
    std::int64_t NowUnix() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    /** Largest ytcfg object read; the same cap ParseJson applies to it. */
    constexpr std::size_t MaxYtcfgBytes = 8ull * 1024 * 1024;
    /** ytcfg.set({ calls looked at per page. The real page has a handful (recon 2026-11-25). */
    constexpr int MaxYtcfgBlocks = 64;

    /**
     * Finds the end of the JSON object starting at Text[Start] == '{' (string-aware), looking at
     * most MaxBytes ahead. npos if unbalanced within that span.
     */
    std::size_t FindObjectEnd(const std::string_view Text, const std::size_t Start, const std::size_t MaxBytes) {
        std::size_t Depth = 0;
        bool bInString = false;
        const std::size_t Limit = Text.size() - Start > MaxBytes ? Start + MaxBytes : Text.size();
        for (std::size_t Index = Start; Index < Limit; ++Index) {
            const char Character = Text[Index];
            if (bInString) {
                if (Character == '\\') {
                    ++Index;
                } else if (Character == '"') {
                    bInString = false;
                }
                continue;
            }
            if (Character == '"') {
                bInString = true;
            } else if (Character == '{') {
                ++Depth;
            } else if (Character == '}') {
                if (--Depth == 0) {
                    return Index;
                }
            }
        }
        return std::string_view::npos;
    }

    std::string StringOr(const nlohmann::json& Json, const char* Key, std::string Default = {}) {
        const auto It = Json.find(Key);
        if (It == Json.end()) {
            return Default;
        }
        if (It->is_string()) {
            return It->get<std::string>();
        }
        if (It->is_number_integer()) {
            return std::to_string(It->get<long long>());
        }
        return Default;
    }

    bool BoolOr(const nlohmann::json& Json, const char* Key, const bool bDefault) {
        const auto It = Json.find(Key);
        return (It != Json.end() && It->is_boolean()) ? It->get<bool>() : bDefault;
    }

    /**
     * An integer in [Min, Max], else Default. json::value() throws on a string or object, and
     * nothing above catches it: a damaged cache file or an odd ytcfg took the engine down (ADR-0236).
     */
    std::int64_t IntOr(const nlohmann::json& Json, const char* Key, const std::int64_t Default, const std::int64_t Min, const std::int64_t Max) {
        const auto It = Json.find(Key);
        if (It == Json.end() || !It->is_number_integer()) {
            return Default;
        }
        if (It->is_number_unsigned()) {
            const std::uint64_t Value = It->get<std::uint64_t>();
            return Value <= static_cast<std::uint64_t>(Max) && static_cast<std::int64_t>(Value) >= Min ? static_cast<std::int64_t>(Value) : Default;
        }
        const std::int64_t Value = It->get<std::int64_t>();
        return Value >= Min && Value <= Max ? Value : Default;
    }

    constexpr std::int64_t IntMax = std::numeric_limits<int>::max();
} // namespace

nlohmann::json InnerTubeConfig::ToJson() const {
    return {{"client_name", ClientName},        {"client_version", ClientVersion}, {"client_name_id", ClientNameId},
            {"api_key", ApiKey},                {"visitor_data", VisitorData},     {"hl", Hl},
            {"gl", Gl},                         {"player_js_url", PlayerJsUrl},    {"player_id", PlayerId},
            {"logged_in", bLoggedIn},           {"is_subscriber", bIsSubscriber},  {"session_index", SessionIndex},
            {"datasync_id", DataSyncId},        {"fetched_at", FetchedAtUnix},     {"authuser", FetchedForAuthUser}};
}

InnerTubeConfig InnerTubeConfig::FromJson(const nlohmann::json& Json) {
    InnerTubeConfig Config;
    if (!Json.is_object()) {
        return Config;
    }
    Config.ClientName = StringOr(Json, "client_name", Config.ClientName);
    Config.ClientVersion = StringOr(Json, "client_version");
    Config.ClientNameId = static_cast<int>(IntOr(Json, "client_name_id", 67, 1, IntMax));
    Config.ApiKey = StringOr(Json, "api_key");
    Config.VisitorData = StringOr(Json, "visitor_data");
    Config.Hl = StringOr(Json, "hl", Config.Hl);
    Config.Gl = StringOr(Json, "gl", Config.Gl);
    Config.PlayerJsUrl = StringOr(Json, "player_js_url");
    Config.PlayerId = StringOr(Json, "player_id");
    Config.bLoggedIn = BoolOr(Json, "logged_in", false);
    Config.bIsSubscriber = BoolOr(Json, "is_subscriber", false);
    Config.SessionIndex = StringOr(Json, "session_index", "0");
    Config.DataSyncId = StringOr(Json, "datasync_id");
    // A wrong-typed or out-of-range field reads as missing: fetched_at 0 is stale, so the cache refetches.
    Config.FetchedAtUnix = IntOr(Json, "fetched_at", 0, 0, std::numeric_limits<std::int64_t>::max());
    Config.FetchedForAuthUser = static_cast<int>(IntOr(Json, "authuser", Config.FetchedForAuthUser, 0, IntMax));
    return Config;
}

Result<InnerTubeConfig> ContextBootstrap::ExtractYtcfg(const std::string_view Html) {
    nlohmann::json Merged = nlohmann::json::object();
    static constexpr std::string_view Marker = "ytcfg.set(";
    // Each scan is capped and so is the number of scans: a page of unclosed "ytcfg.set({" made
    // every marker scan to the end of the page, quadratic in its size (ADR-0238).
    int Blocks = 0;
    for (std::size_t Found = Html.find(Marker); Found != std::string_view::npos && Blocks < MaxYtcfgBlocks;
         Found = Html.find(Marker, Found + Marker.size())) {
        const std::size_t Open = Found + Marker.size();
        if (Open >= Html.size() || Html[Open] != '{') {
            continue; // ytcfg.set("KEY", value) form: not needed
        }
        ++Blocks;
        const std::size_t Close = FindObjectEnd(Html, Open, MaxYtcfgBytes);
        if (Close == std::string_view::npos) {
            continue;
        }
        Result<nlohmann::json> Object = ParseJson(Html.substr(Open, Close - Open + 1), JsonLimits{.MaxDepth = 64, .MaxBytes = MaxYtcfgBytes});
        if (Object && Object->is_object()) {
            Merged.update(*Object);
        }
    }

    InnerTubeConfig Config;
    Config.ClientVersion = StringOr(Merged, "INNERTUBE_CLIENT_VERSION");
    if (Config.ClientVersion.empty()) {
        return MakeError(ErrorCode::ParseError, "no ytcfg INNERTUBE_CLIENT_VERSION in page");
    }
    Config.ClientName = StringOr(Merged, "INNERTUBE_CLIENT_NAME", "WEB_REMIX");
    Config.ApiKey = StringOr(Merged, "INNERTUBE_API_KEY");
    Config.VisitorData = StringOr(Merged, "VISITOR_DATA");
    Config.Hl = StringOr(Merged, "HL", "en");
    Config.Gl = StringOr(Merged, "GL", "US");
    Config.bLoggedIn = BoolOr(Merged, "LOGGED_IN", false);
    Config.bIsSubscriber = BoolOr(Merged, "IS_SUBSCRIBER", false);
    Config.SessionIndex = StringOr(Merged, "SESSION_INDEX", "0");
    Config.DataSyncId = StringOr(Merged, "DATASYNC_ID");
    Config.ClientNameId = static_cast<int>(IntOr(Merged, "INNERTUBE_CONTEXT_CLIENT_NAME", Config.ClientNameId, 1, IntMax));
    if (const auto Players = Merged.find("WEB_PLAYER_CONTEXT_CONFIGS"); Players != Merged.end() && Players->is_object()) {
        for (const auto& [Name, Player] : Players->items()) {
            if (Player.is_object() && Player.contains("jsUrl") && Player["jsUrl"].is_string()) {
                Config.PlayerJsUrl = Player["jsUrl"].get<std::string>();
                break;
            }
        }
    }
    // "/s/player/<id>/player_es6.vflset/..." -> "<id>"
    if (const std::size_t P = Config.PlayerJsUrl.find("/player/"); P != std::string::npos) {
        const std::size_t Start = P + 8;
        Config.PlayerId = Config.PlayerJsUrl.substr(Start, Config.PlayerJsUrl.find('/', Start) - Start);
    }
    return Config;
}

bool ContextBootstrap::IsWithinTtl(const std::int64_t FetchedAtUnix, const std::int64_t Now, const std::chrono::seconds MaxAge) {
    constexpr std::int64_t AllowedSkew = 300; // a clock corrected by a few minutes isn't a reason to refetch
    if (FetchedAtUnix < 0 || FetchedAtUnix > Now + AllowedSkew) {
        return false; // from the future: a clock that was ahead, or a damaged file
    }
    return Now - FetchedAtUnix < MaxAge.count();
}

ContextBootstrap::ContextBootstrap(HttpClient& InHttp, std::filesystem::path InCacheFile, const std::chrono::seconds InTtl)
    : Http(InHttp), CacheFile(std::move(InCacheFile)), Ttl(InTtl) {}

void ContextBootstrap::Invalidate() {
    std::scoped_lock Lock(Mutex);
    Cached.reset();
    std::error_code Ec;
    std::filesystem::remove(CacheFile, Ec);
}

Result<InnerTubeConfig> ContextBootstrap::Get(const CookieJar* Cookies, const bool bForceRefresh, const int AuthUser) {
    std::scoped_lock Lock(Mutex);
    const std::int64_t Now = NowUnix();
    const bool bWantLoggedIn = Cookies && Cookies->HasSignedInSession();

    // Memory, then disk cache.
    if (!Cached && !bForceRefresh) {
        if (std::ifstream File(CacheFile, std::ios::binary); File) {
            const std::string Text((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
            if (Result<nlohmann::json> Json = ParseJson(Text, JsonLimits{.MaxDepth = 8, .MaxBytes = 1024 * 1024}); Json) {
                Cached = InnerTubeConfig::FromJson(*Json);
            }
        }
    }
    if (Cached && !bForceRefresh && !Cached->ClientVersion.empty() && IsWithinTtl(Cached->FetchedAtUnix, Now, Ttl) &&
        Cached->bLoggedIn == bWantLoggedIn && (!bWantLoggedIn || Cached->FetchedForAuthUser == AuthUser)) {
        return *Cached;
    }

    HttpRequest Request;
    // The page's ytcfg (IS_SUBSCRIBER, DATASYNC_ID, SESSION_INDEX) belongs to the account the URL names.
    Request.Url = bWantLoggedIn && AuthUser > 0 ? std::format("https://music.youtube.com/?authuser={}", AuthUser) : std::string("https://music.youtube.com/");
    Request.Headers["Accept-Language"] = "en-US,en;q=0.9";
    if (bWantLoggedIn) {
        Request.Headers["Cookie"] = Cookies->ToHeader();
    } else {
        // Signed-out visitors get bounced through a consent page that relies on a cookie; our
        // curl has no cookie engine, so that became a redirect loop (found by the Phase 3
        // spike). SOCS=CAI is the "reject all non-essential" consent: privacy-preserving.
        Request.Headers["Cookie"] = "SOCS=CAI";
    }
    Result<HttpResponse> Response = Http.Send(Request);
    if (!Response) {
        // Offline: a stale config beats none.
        if (Cached && !Cached->ClientVersion.empty()) {
            YTM_LOG(LogInnerTube, Warning, "Context refresh failed ({}); using cached config from {}", Response.error().ToString(), Cached->FetchedAtUnix);
            return *Cached;
        }
        return std::unexpected(Response.error());
    }
    if (Response->Status != 200) {
        return MakeError(ErrorCode::HttpError, "music.youtube.com returned an unexpected status", static_cast<int>(Response->Status));
    }

    Result<InnerTubeConfig> Config = ExtractYtcfg(Response->Body);
    if (!Config) {
        YTM_LOG(LogParserDrift, Error, "ytcfg extraction failed: {}", Config.error().ToString());
        return Config;
    }
    Config->FetchedAtUnix = Now;
    Config->FetchedForAuthUser = bWantLoggedIn ? AuthUser : 0;
    if (bWantLoggedIn && !Config->bLoggedIn) {
        YTM_LOG(LogAuth, Warning, "Cookies were sent but the page reports LOGGED_IN=false (session expired?)");
    }
    YTM_LOG(LogInnerTube, Info, "InnerTube context: {} {} hl={} gl={} player={} loggedIn={} premium={}", Config->ClientName,
            Config->ClientVersion, Config->Hl, Config->Gl, Config->PlayerId, Config->bLoggedIn, Config->bIsSubscriber);

    Cached = *Config;
    std::error_code Ec;
    std::filesystem::create_directories(CacheFile.parent_path(), Ec);
    // Durable, link-safe replace (SafeFs rules, M0-10); a failed write only costs a refetch.
    const std::string Text = Cached->ToJson().dump();
    if (Result<void> Written = WriteFileAtomic(CacheFile, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())); !Written) {
        YTM_LOG(LogInnerTube, Warning, "Couldn't cache the InnerTube context: {}", Written.error().ToString());
    }
    return *Config;
}

} // namespace unsignedhx
