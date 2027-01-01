#include "engine/Public/Stream/StreamResolver.h"

#include "engine/Public/InnerTube/ClientProfile.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <regex>
#include <sstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"

namespace unsignedhx {

namespace StreamParsing {

std::string UrlDecode(std::string_view Text) {
    // Exactly two hex digits after '%'. from_chars alone took "%-1" as -1 (it accepts a sign).
    const auto HexValue = [](const char Digit) -> int {
        if (Digit >= '0' && Digit <= '9') { return Digit - '0'; }
        if (Digit >= 'a' && Digit <= 'f') { return Digit - 'a' + 10; }
        if (Digit >= 'A' && Digit <= 'F') { return Digit - 'A' + 10; }
        return -1;
    };
    std::string Out;
    Out.reserve(Text.size());
    for (std::size_t I = 0; I < Text.size(); ++I) {
        const char C = Text[I];
        if (C == '+') {
            Out.push_back(' ');
        } else if (C == '%' && I + 2 < Text.size()) {
            const int High = HexValue(Text[I + 1]);
            const int Low = HexValue(Text[I + 2]);
            if (High >= 0 && Low >= 0) {
                Out.push_back(static_cast<char>(High * 16 + Low));
                I += 2;
            } else {
                Out.push_back(C);
            }
        } else {
            Out.push_back(C);
        }
    }
    return Out;
}

std::string UrlEncode(std::string_view Text) {
    static constexpr char Hex[] = "0123456789ABCDEF";
    std::string Out;
    for (const unsigned char C : Text) {
        if (std::isalnum(C) || C == '-' || C == '_' || C == '.' || C == '~') {
            Out.push_back(static_cast<char>(C));
        } else {
            Out.push_back('%');
            Out.push_back(Hex[C >> 4]);
            Out.push_back(Hex[C & 0xF]);
        }
    }
    return Out;
}

std::map<std::string, std::string> ParseQuery(std::string_view Query) {
    std::map<std::string, std::string> Out;
    while (!Query.empty()) {
        const std::size_t Amp = Query.find('&');
        const std::string_view Pair = Query.substr(0, Amp);
        if (!Pair.empty()) {
            const std::size_t Eq = Pair.find('=');
            Out[UrlDecode(Pair.substr(0, Eq))] = Eq == std::string_view::npos ? std::string() : UrlDecode(Pair.substr(Eq + 1));
        }
        if (Amp == std::string_view::npos) {
            break;
        }
        Query.remove_prefix(Amp + 1);
    }
    return Out;
}

std::string GetQueryParam(std::string_view Url, std::string_view Name) {
    const std::size_t Question = Url.find('?');
    if (Question == std::string_view::npos) {
        return {};
    }
    const auto Params = ParseQuery(Url.substr(Question + 1));
    const auto It = Params.find(std::string(Name));
    return It == Params.end() ? std::string() : It->second;
}

std::string SetQueryParam(std::string_view Url, std::string_view Name, std::string_view Value) {
    const std::size_t Question = Url.find('?');
    const std::string Encoded = std::string(Name) + "=" + UrlEncode(Value);
    if (Question == std::string_view::npos) {
        return std::string(Url) + "?" + Encoded;
    }
    std::string Out(Url.substr(0, Question + 1));
    std::string_view Query = Url.substr(Question + 1);
    bool bReplaced = false;
    bool bFirst = true;
    while (true) {
        const std::size_t Amp = Query.find('&');
        const std::string_view Pair = Query.substr(0, Amp);
        if (!Pair.empty()) {
            const std::string_view Key = Pair.substr(0, Pair.find('='));
            if (!bFirst) {
                Out.push_back('&');
            }
            bFirst = false;
            if (UrlDecode(Key) == Name) {
                Out += Encoded;
                bReplaced = true;
            } else {
                Out += Pair;
            }
        }
        if (Amp == std::string_view::npos) {
            break;
        }
        Query.remove_prefix(Amp + 1);
    }
    if (!bReplaced) {
        if (!bFirst) {
            Out.push_back('&');
        }
        Out += Encoded;
    }
    return Out;
}

PlaybackTracking AttributeTracking(const PlaybackTracking& Tracking, const std::string_view ClientName, const std::string_view ClientVersion) {
    PlaybackTracking Out = Tracking;
    for (std::string* Ping : {&Out.PlaybackUrl, &Out.WatchtimeUrl}) {
        if (Ping->empty()) {
            continue;
        }
        *Ping = SetQueryParam(*Ping, "c", ClientName);
        if (!ClientVersion.empty()) {
            *Ping = SetQueryParam(*Ping, "cver", ClientVersion);
        }
        *Ping = SetQueryParam(*Ping, "cplayer", "UNIPLAYER");
    }
    return Out;
}

int ExtractSignatureTimestamp(std::string_view BaseJs) {
    // Linear scan instead of std::regex over 2.7 MB (std::regex is slow and recursive).
    for (const std::string_view Key : {std::string_view("signatureTimestamp:"), std::string_view("sts:")}) {
        std::size_t Pos = 0;
        while ((Pos = BaseJs.find(Key, Pos)) != std::string_view::npos) {
            Pos += Key.size();
            while (Pos < BaseJs.size() && BaseJs[Pos] == ' ') {
                ++Pos;
            }
            int Value = 0;
            const auto [Ptr, Ec] = std::from_chars(BaseJs.data() + Pos, BaseJs.data() + BaseJs.size(), Value);
            if (Ec == std::errc() && Ptr - (BaseJs.data() + Pos) == 5) {
                return Value;
            }
        }
    }
    return 0;
}

PlayerInfo ParsePlayerResponse(const nlohmann::json& Response) {
    PlayerInfo Info;
    if (!Response.is_object()) {
        Info.Status = "ERROR";
        Info.Reason = "malformed /player response";
        return Info;
    }
    const auto Str = [](const nlohmann::json& Obj, const char* Key) {
        const auto It = Obj.find(Key);
        return It != Obj.end() && It->is_string() ? It->get<std::string>() : std::string();
    };
    if (const auto P = Response.find("playabilityStatus"); P != Response.end() && P->is_object()) {
        Info.Status = Str(*P, "status");
        Info.Reason = Str(*P, "reason");
    }
    if (Info.Status.empty()) {
        Info.Status = "ERROR";
    }
    if (const auto D = Response.find("videoDetails"); D != Response.end() && D->is_object()) {
        const std::string Length = Str(*D, "lengthSeconds");
        std::from_chars(Length.data(), Length.data() + Length.size(), Info.LengthSeconds);
    }
    const nlohmann::json::json_pointer LoudnessPtr("/playerConfig/audioConfig/loudnessDb");
    if (Response.contains(LoudnessPtr) && Response[LoudnessPtr].is_number()) {
        // Response data: keep only a plausible finite value, so the later cast to float is defined
        // (a JSON number like 1e300 overflows float) and the gain stays sane (ADR-0235, R-07).
        if (const double Db = Response[LoudnessPtr].get<double>(); std::isfinite(Db) && Db >= -100.0 && Db <= 100.0) {
            Info.LoudnessDb = Db;
        }
    }
    for (const auto& [Pointer, Target] : {std::pair{"/playbackTracking/videostatsPlaybackUrl/baseUrl", &Info.Tracking.PlaybackUrl},
                                          std::pair{"/playbackTracking/videostatsWatchtimeUrl/baseUrl", &Info.Tracking.WatchtimeUrl}}) {
        const nlohmann::json::json_pointer Ptr(Pointer);
        if (Response.contains(Ptr) && Response[Ptr].is_string()) {
            *Target = Response[Ptr].get<std::string>();
        }
    }
    const auto S = Response.find("streamingData");
    if (S == Response.end() || !S->is_object()) {
        return Info;
    }
    Info.bHasSabr = S->contains("serverAbrStreamingUrl");
    const auto Formats = S->find("adaptiveFormats");
    if (Formats == S->end() || !Formats->is_array()) {
        return Info;
    }
    for (const auto& F : *Formats) {
        if (!F.is_object()) {
            continue;
        }
        AudioFormat A;
        A.MimeType = Str(F, "mimeType");
        if (!A.MimeType.starts_with("audio/")) {
            continue;
        }
        A.Itag = F.value("itag", 0);
        A.Bitrate = F.value("bitrate", 0);
        const std::string Length = Str(F, "contentLength");
        std::from_chars(Length.data(), Length.data() + Length.size(), A.ContentLength);
        A.Url = Str(F, "url");
        A.SignatureCipher = Str(F, "signatureCipher");
        if (A.SignatureCipher.empty()) {
            A.SignatureCipher = Str(F, "cipher");
        }
        if (A.Itag > 0 && (!A.Url.empty() || !A.SignatureCipher.empty())) {
            Info.AudioFormats.push_back(std::move(A));
        }
    }
    return Info;
}

std::optional<Error> MapPlayability(const PlayerInfo& Info) {
    if (Info.Status == "OK") {
        return std::nullopt;
    }
    std::string Lower = Info.Reason;
    std::ranges::transform(Lower, Lower.begin(), [](const unsigned char C) { return static_cast<char>(std::tolower(C)); });
    if (Lower.find("bot") != std::string::npos) {
        return Error{ErrorCode::BotCheck, Info.Reason};
    }
    if (Lower.find("country") != std::string::npos || Lower.find("region") != std::string::npos) {
        return Error{ErrorCode::RegionRestricted, Info.Reason};
    }
    if (Info.Status == "LOGIN_REQUIRED") {
        // Age-restricted tracks also land here ("Sign in to confirm your age").
        return Error{ErrorCode::NotSignedIn, Info.Reason.empty() ? "sign-in required" : Info.Reason};
    }
    if (Info.Status == "ERROR") {
        return Error{ErrorCode::NotFound, Info.Reason.empty() ? "video unavailable" : Info.Reason};
    }
    return Error{ErrorCode::Unplayable, Info.Status + (Info.Reason.empty() ? "" : ": " + Info.Reason)};
}

const AudioFormat* SelectFormat(const std::vector<AudioFormat>& Formats, const AudioQuality Quality) {
    std::vector<int> Preference;
    switch (Quality) {
    case AudioQuality::Auto:
    case AudioQuality::High:
        Preference = {141, 140, 139};
        break;
    case AudioQuality::Normal:
        Preference = {140, 141, 139};
        break;
    case AudioQuality::Low:
        Preference = {139, 140, 141};
        break;
    }
    for (const int Itag : Preference) {
        for (const AudioFormat& F : Formats) {
            if (F.Itag == Itag && F.MimeType.starts_with("audio/mp4")) {
                return &F;
            }
        }
    }
    return nullptr;
}

} // namespace StreamParsing

StreamResolver::StreamResolver(HttpClient& InHttp, InnerTubeClient& InClient, CipherSolver& InSolver, std::filesystem::path InCacheDir)
    : Http(InHttp), Client(InClient), Solver(InSolver), CacheDir(std::move(InCacheDir)) {}

Result<int> StreamResolver::EnsurePlayer(const std::string& PlayerId, const std::string& PlayerJsUrl) {
    // The id comes from ytcfg (or the on-disk context cache) and is about to become a file
    // name: validate it before any path is built, or "..\\x" reads and writes outside CacheDir.
    if (!CipherSolver::IsValidPlayerId(PlayerId)) {
        YTM_LOG(LogStream, Error, "Refusing a malformed player id ({} bytes)", PlayerId.size());
        return MakeError(ErrorCode::InvalidArgument, "bad player id");
    }
    std::scoped_lock Lock(Mutex);
    const std::filesystem::path StsFile = CacheDir / (PlayerId + ".sts");
    int Sts = 0;
    if (const auto It = SignatureTimestamps.find(PlayerId); It != SignatureTimestamps.end()) {
        Sts = It->second;
    } else if (std::ifstream In(StsFile); In) {
        In >> Sts;
    }
    if (Sts > 0 && (Solver.IsPrepared(PlayerId) || Solver.PreparePlayer(PlayerId, ""))) {
        SignatureTimestamps[PlayerId] = Sts;
        return Sts;
    }
    // New player version: download base.js once. Only same-origin paths from ytcfg are used.
    if (!PlayerJsUrl.starts_with("/s/player/")) {
        return MakeError(ErrorCode::ParseError, "unexpected player JS path");
    }
    YTM_LOG(LogStream, Info, "New player {}; downloading base.js", PlayerId);
    Result<HttpResponse> Js = Http.Send(HttpRequest{.Url = "https://music.youtube.com" + PlayerJsUrl, .MaxResponseBytes = 16 * 1024 * 1024});
    if (!Js) {
        return std::unexpected(Js.error());
    }
    if (Js->Status != 200) {
        return MakeError(ErrorCode::HttpError, "base.js download failed", static_cast<int>(Js->Status));
    }
    Sts = StreamParsing::ExtractSignatureTimestamp(Js->Body);
    if (Sts == 0) {
        YTM_LOG(LogStream, Error, "No signatureTimestamp in player {}", PlayerId);
        return MakeError(ErrorCode::ParseError, "signatureTimestamp not found in base.js");
    }
    if (Result<void> Prepared = Solver.PreparePlayer(PlayerId, Js->Body); !Prepared) {
        return std::unexpected(Prepared.error());
    }
    std::error_code Ec;
    std::filesystem::create_directories(CacheDir, Ec);
    // Durable, link-safe replace (SafeFs rules, M0-10); a failed write only costs a refetch.
    const std::string StsText = std::to_string(Sts);
    if (Result<void> Written = WriteFileAtomic(StsFile, std::span(reinterpret_cast<const std::uint8_t*>(StsText.data()), StsText.size())); !Written) {
        YTM_LOG(LogStream, Warning, "Couldn't cache the signature timestamp: {}", Written.error().ToString());
    }
    SignatureTimestamps[PlayerId] = Sts;
    return Sts;
}

std::vector<const ClientProfile*> StreamResolver::GetStrategyChain() const {
    // nullptr = the default WEB_REMIX client (with the account session when signed in).
    // Signed in (Premium): WEB_REMIX only; it is the client that carries the account, and
    // Premium URLs need no GVS PoToken. Signed out: WEB_REMIX first, ANDROID_VR as a backstop
    // for answers with no usable format (SABR-only, unplayable). Neither gets full-length
    // signed-out streams: googlevideo 403s past ~1 minute without a PoToken (ADR-0017).
    if (Client.HasSession()) {
        return {nullptr};
    }
    return {nullptr, &ClientProfiles::AndroidVr()};
}

Result<ResolvedStream> StreamResolver::Resolve(const std::string& VideoId, const AudioQuality Quality) {
    static const std::regex VideoIdPattern("^[A-Za-z0-9_-]{11}$");
    if (!std::regex_match(VideoId, VideoIdPattern)) {
        return MakeError(ErrorCode::InvalidArgument, "bad video id");
    }
    Error Last{ErrorCode::Unknown, "no client strategy"};
    for (const ClientProfile* Profile : GetStrategyChain()) {
        Result<ResolvedStream> Stream = ResolveAs(Profile, VideoId, Quality);
        if (Stream) {
            return Stream;
        }
        Last = Stream.error();
        // Errors that no other client would change: stop the chain.
        switch (Last.Code) {
            case ErrorCode::InvalidArgument:
            case ErrorCode::NotFound:
            case ErrorCode::RegionRestricted:
            case ErrorCode::Cancelled:
            case ErrorCode::NetworkUnavailable:
            case ErrorCode::RateLimited:
                return std::unexpected(Last);
            // Listed one by one, not `default:`, so a new ErrorCode is a compile warning here (CONVENTIONS.md).
            case ErrorCode::None:
            case ErrorCode::Unknown:
            case ErrorCode::InvalidState:
            case ErrorCode::IoError:
            case ErrorCode::ParseError:
            case ErrorCode::SchemaViolation:
            case ErrorCode::Timeout:
            case ErrorCode::HttpError:
            case ErrorCode::NotSignedIn:
            case ErrorCode::AuthExpired:
            case ErrorCode::Forbidden:
            case ErrorCode::BotCheck:
            case ErrorCode::Unplayable:
            case ErrorCode::NeedsFallback:
            case ErrorCode::DecodeError:
            case ErrorCode::DeviceError:
            case ErrorCode::CryptoError:
            case ErrorCode::WebViewOutdated:
            case ErrorCode::KeyLost:
                YTM_LOG(LogStream, Info, "{}: {} failed ({}); trying the next client", VideoId, Profile ? Profile->ClientName : std::string("WEB_REMIX"),
                        Last.ToString());
                break;
        }
    }
    return std::unexpected(Last);
}

Result<ResolvedStream> StreamResolver::ResolveAs(const ClientProfile* Profile, const std::string& VideoId, const AudioQuality Quality) {
    const bool bNeedsJs = !Profile || Profile->bRequiresJsPlayer;
    nlohmann::json Request = {{"videoId", VideoId}, {"racyCheckOk", true}, {"contentCheckOk", true}};
    if (bNeedsJs) {
        Result<InnerTubeConfig> Config = Client.GetConfig();
        if (!Config) {
            return std::unexpected(Config.error());
        }
        Result<int> Sts = EnsurePlayer(Config->PlayerId, Config->PlayerJsUrl);
        if (!Sts) {
            return std::unexpected(Sts.error());
        }
        Request["playbackContext"] = {{"contentPlaybackContext", {{"signatureTimestamp", *Sts}, {"html5Preference", "HTML5_PREF_WANTS"}}}};
    }
    Result<nlohmann::json> Response = Profile ? Client.PostAs(*Profile, "player", std::move(Request)) : Client.Post("player", std::move(Request));
    if (!Response) {
        return std::unexpected(Response.error());
    }
    const PlayerInfo Info = StreamParsing::ParsePlayerResponse(*Response);
    if (const auto Failure = StreamParsing::MapPlayability(Info)) {
        YTM_LOG(LogStream, Info, "{} not playable: {}", VideoId, Failure->Message);
        return std::unexpected(*Failure);
    }
    const AudioFormat* Format = StreamParsing::SelectFormat(Info.AudioFormats, Quality);
    if (!Format) {
        if (Info.bHasSabr) {
            YTM_LOG(LogStream, Warning, "{}: only SABR offered; native path unavailable", VideoId);
            return MakeError(ErrorCode::NeedsFallback, "only SABR streaming offered");
        }
        return MakeError(ErrorCode::Unplayable, "no AAC audio format offered");
    }

    // Collect the challenges: the signature (if ciphered) and the n parameter.
    std::string Url = Format->Url;
    std::string Sig;
    std::string SigParam = "signature";
    if (Url.empty()) {
        if (!bNeedsJs) {
            return MakeError(ErrorCode::ParseError, "ciphered URL from a client without player JS");
        }
        const auto Cipher = StreamParsing::ParseQuery(Format->SignatureCipher);
        const auto UrlIt = Cipher.find("url");
        const auto SIt = Cipher.find("s");
        if (UrlIt == Cipher.end() || SIt == Cipher.end()) {
            return MakeError(ErrorCode::ParseError, "malformed signatureCipher");
        }
        Url = UrlIt->second;
        Sig = SIt->second;
        if (const auto Sp = Cipher.find("sp"); Sp != Cipher.end() && !Sp->second.empty()) {
            SigParam = Sp->second;
        }
    }
    // Only ever hand googlevideo URLs to the fetcher.
    static const std::regex HostPattern(R"(^https://[a-z0-9-]+(\.[a-z0-9-]+)*\.googlevideo\.com/)");
    if (!std::regex_search(Url, HostPattern)) {
        return MakeError(ErrorCode::ParseError, "stream URL is not on googlevideo.com");
    }
    // Clients without the player JS hand out URLs that are usable as given.
    const std::string N = bNeedsJs ? StreamParsing::GetQueryParam(Url, "n") : std::string();
    std::vector<std::string> SigChallenges;
    std::vector<std::string> NChallenges;
    if (!Sig.empty()) {
        SigChallenges.push_back(Sig);
    }
    if (!N.empty()) {
        NChallenges.push_back(N);
    }
    if (!SigChallenges.empty() || !NChallenges.empty()) {
        Result<CipherSolver::Solutions> Solved = Solver.Solve(SigChallenges, NChallenges);
        if (!Solved) {
            YTM_LOG(LogStream, Error, "{}: challenge solving failed: {}", VideoId, Solved.error().ToString());
            return MakeError(ErrorCode::NeedsFallback, "cipher solver failed: " + Solved.error().Message);
        }
        if (!Sig.empty()) {
            const auto Answer = Solved->Sig.find(Sig);
            if (Answer == Solved->Sig.end()) {
                return MakeError(ErrorCode::NeedsFallback, "signature challenge unanswered");
            }
            Url = StreamParsing::SetQueryParam(Url, SigParam, Answer->second);
        }
        if (!N.empty()) {
            const auto Answer = Solved->N.find(N);
            if (Answer == Solved->N.end()) {
                return MakeError(ErrorCode::NeedsFallback, "n challenge unanswered");
            }
            Url = StreamParsing::SetQueryParam(Url, "n", Answer->second);
        }
    }

    ResolvedStream Out;
    Out.Url = std::move(Url);
    Out.Itag = Format->Itag;
    Out.MimeType = Format->MimeType;
    Out.ContentLength = Format->ContentLength;
    if (Out.ContentLength == 0) {
        const std::string Clen = StreamParsing::GetQueryParam(Out.Url, "clen");
        std::from_chars(Clen.data(), Clen.data() + Clen.size(), Out.ContentLength);
    }
    const std::string Expire = StreamParsing::GetQueryParam(Out.Url, "expire");
    std::from_chars(Expire.data(), Expire.data() + Expire.size(), Out.ExpiresAtUnix);
    Out.LoudnessDb = Info.LoudnessDb;
    Out.ClientName = Profile ? Profile->ClientName : std::string("WEB_REMIX");
    Out.Tracking = Info.Tracking;
    // The baseUrls carry no client identity (ns=yt); the web player adds it when it pings. Without
    // c=WEB_REMIX a play is credited to plain YouTube: it lands in YouTube's watch history, not
    // YouTube Music's (seen live 2026-11-26). Attribute pings to the client that resolved.
    std::string ClientVersion = Profile ? Profile->ClientVersion : std::string();
    if (!Profile) {
        if (Result<InnerTubeConfig> Config = Client.GetConfig(); Config) {
            ClientVersion = Config->ClientVersion;
        }
    }
    Out.Tracking = StreamParsing::AttributeTracking(Out.Tracking, Out.ClientName, ClientVersion);
    Out.LengthSeconds = Info.LengthSeconds;
    YTM_LOG(LogStream, Info, "Resolved {} -> itag {} ({} bytes) via {}", VideoId, Out.Itag, Out.ContentLength, Out.ClientName);
    return Out;
}

Result<PlaybackTracking> StreamResolver::FetchTracking(const std::string& VideoId) {
    Result<InnerTubeConfig> Config = Client.GetConfig();
    if (!Config) {
        return std::unexpected(Config.error());
    }
    // No signatureTimestamp: the formats this response carries are never used.
    nlohmann::json Request = {{"videoId", VideoId}, {"racyCheckOk", true}, {"contentCheckOk", true}};
    Result<nlohmann::json> Response = Client.Post("player", std::move(Request));
    if (!Response) {
        return std::unexpected(Response.error());
    }
    const PlayerInfo Info = StreamParsing::ParsePlayerResponse(*Response);
    if (const auto Failure = StreamParsing::MapPlayability(Info)) {
        return std::unexpected(*Failure);
    }
    if (Info.Tracking.PlaybackUrl.empty()) {
        return MakeError(ErrorCode::ParseError, "no playback tracking in /player");
    }
    return StreamParsing::AttributeTracking(Info.Tracking, "WEB_REMIX", Config->ClientVersion);
}

} // namespace unsignedhx
