#include "engine/Public/Lyrics/LrclibProvider.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "engine/Private/Lyrics/LyricsText.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/Lyrics/LrcParser.h"

namespace unsignedhx::Lyrics {

namespace {
    using nlohmann::json;

    /** The only host this provider ever talks to. */
    constexpr std::string_view Base = "https://lrclib.net/api/";

    /** LRCLIB answers are small and flat; anything deeper is not an LRCLIB answer. */
    constexpr JsonLimits LrclibJsonLimits{.MaxDepth = 16, .MaxBytes = LrclibProvider::MaxSearchBytes};

    /** A string member, or empty if it is missing or not a string. Never throws. */
    std::string_view StringField(const json& Object, const char* Key) {
        const auto It = Object.find(Key);
        if (It == Object.end() || !It->is_string()) {
            return {};
        }
        return It->get_ref<const std::string&>();
    }

    /** A record's duration in ms (LRCLIB sends seconds as a number), or nullopt. */
    std::optional<std::int64_t> DurationField(const json& Object) {
        const auto It = Object.find("duration");
        if (It == Object.end() || !It->is_number()) {
            return std::nullopt;
        }
        const double Seconds = It->get<double>();
        if (!std::isfinite(Seconds) || Seconds < 0.0 || Seconds > 86'400.0) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(std::llround(Seconds * 1000.0));
    }

    /** True if "instrumental" is the boolean true. */
    bool IsInstrumental(const json& Object) {
        const auto It = Object.find("instrumental");
        return It != Object.end() && It->is_boolean() && It->get<bool>();
    }

    /** Builds the document for one record: synced LRC if present, else plain. */
    std::optional<Document> RecordToDocument(const json& Record, const TrackQuery& Query) {
        const std::string_view Synced = StringField(Record, "syncedLyrics");
        Document Doc;
        if (!Detail::Trim(Synced).empty()) {
            Doc = ParseLrc(Synced, Query.DurationMs);
        }
        if (!Doc.bSynced) {
            const std::string_view Plain = StringField(Record, "plainLyrics");
            if (Detail::Trim(Plain).empty()) {
                return std::nullopt;
            }
            Doc = ParsePlain(Plain);
        }
        if (Doc.Lines.empty()) {
            return std::nullopt;
        }
        Doc.VideoId = Query.VideoId;
        Doc.Origin = Source::Lrclib;
        Doc.Attribution = "LRCLIB";
        return Doc;
    }

    /** True if the two normalised strings are equal, or one contains the other (and isn't tiny). */
    bool LooseMatch(const std::string& A, const std::string& B) {
        if (A.empty() || B.empty()) {
            return false;
        }
        if (A == B) {
            return true;
        }
        const std::string& Shorter = A.size() < B.size() ? A : B;
        const std::string& Longer = A.size() < B.size() ? B : A;
        return Shorter.size() >= 3 && Longer.find(Shorter) != std::string::npos;
    }
} // namespace

LrclibProvider::LrclibProvider(SendFn InSend, const bool bInEnabled) : Send(std::move(InSend)), bEnabled(bInEnabled) {}

std::string LrclibProvider::UrlEncode(const std::string_view Text) {
    std::string Out;
    Out.reserve(Text.size() * 3);
    constexpr char Hex[] = "0123456789ABCDEF";
    for (const char C : Text) {
        const auto Byte = static_cast<unsigned char>(C);
        if ((Byte >= 'A' && Byte <= 'Z') || (Byte >= 'a' && Byte <= 'z') || (Byte >= '0' && Byte <= '9') || Byte == '-' || Byte == '_' || Byte == '.' ||
            Byte == '~') {
            Out += C;
        } else {
            Out += '%';
            Out += Hex[Byte >> 4];
            Out += Hex[Byte & 0x0F];
        }
    }
    return Out;
}

std::string LrclibProvider::NormaliseForMatch(const std::string_view Text) {
    std::string Out;
    Out.reserve(Text.size());
    int Depth = 0;
    bool bPendingSpace = false;
    for (const char C : Text) {
        if (C == '(' || C == '[') {
            ++Depth;
            continue;
        }
        if ((C == ')' || C == ']') && Depth > 0) {
            --Depth;
            continue;
        }
        if (Depth > 0) {
            continue;
        }
        const auto Byte = static_cast<unsigned char>(C);
        const bool bWordChar = (Byte >= 'a' && Byte <= 'z') || (Byte >= '0' && Byte <= '9') || Byte >= 0x80 || (Byte >= 'A' && Byte <= 'Z');
        if (!bWordChar) {
            bPendingSpace = !Out.empty();
            continue;
        }
        if (bPendingSpace) {
            Out += ' ';
            bPendingSpace = false;
        }
        Out += (Byte >= 'A' && Byte <= 'Z') ? static_cast<char>(Byte - 'A' + 'a') : C;
    }
    return Out;
}

std::string LrclibProvider::BuildGetUrl(const TrackQuery& Query) {
    const auto Param = [](const std::string& Value) { return UrlEncode(Detail::SanitizeText(Value, MaxParamBytes)); };
    const std::int64_t Seconds = (std::max<std::int64_t>(Query.DurationMs, 0) + 500) / 1000;
    return std::format("{}get?track_name={}&artist_name={}&album_name={}&duration={}", Base, Param(Query.Title), Param(Query.Artist), Param(Query.Album), Seconds);
}

std::string LrclibProvider::BuildSearchUrl(const TrackQuery& Query) {
    const auto Param = [](const std::string& Value) { return UrlEncode(Detail::SanitizeText(Value, MaxParamBytes)); };
    return std::format("{}search?track_name={}&artist_name={}", Base, Param(Query.Title), Param(Query.Artist));
}

std::optional<ProviderAnswer> LrclibProvider::ParseGetResponse(const std::string_view Body, const TrackQuery& Query) {
    Result<json> Parsed = ParseJson(Body, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxGetBytes});
    if (!Parsed || !Parsed->is_object() || IsInstrumental(*Parsed)) {
        return std::nullopt;
    }
    // The server matched the duration already; check again rather than trust it.
    if (const std::optional<std::int64_t> Duration = DurationField(*Parsed); Duration && Query.DurationMs > 0 &&
                                                                              std::llabs(*Duration - Query.DurationMs) > DurationToleranceMs) {
        return std::nullopt;
    }
    std::optional<Document> Doc = RecordToDocument(*Parsed, Query);
    if (!Doc) {
        return std::nullopt;
    }
    const int Score = Doc->bSynced ? Confidence::LrclibExactSynced : Confidence::LrclibPlain;
    return ProviderAnswer{.Doc = std::move(*Doc), .Confidence = Score};
}

std::optional<ProviderAnswer> LrclibProvider::ParseSearchResponse(const std::string_view Body, const TrackQuery& Query) {
    Result<json> Parsed = ParseJson(Body, LrclibJsonLimits);
    if (!Parsed || !Parsed->is_array()) {
        return std::nullopt;
    }
    const std::string WantTitle = NormaliseForMatch(Query.Title);
    const std::string WantArtist = NormaliseForMatch(Query.Artist);
    if (WantTitle.empty() || WantArtist.empty()) {
        return std::nullopt;
    }

    const json* Best = nullptr;
    int BestScore = -1;
    std::int64_t BestDelta = 0;
    bool bBestSynced = false;
    std::size_t Looked = 0;
    for (const json& Record : *Parsed) {
        if (++Looked > MaxCandidates) {
            break;
        }
        if (!Record.is_object() || IsInstrumental(Record)) {
            continue;
        }
        const std::string Title = NormaliseForMatch(StringField(Record, "trackName"));
        const std::string Artist = NormaliseForMatch(StringField(Record, "artistName"));
        const bool bExactTitle = !Title.empty() && Title == WantTitle;
        if (!bExactTitle && !LooseMatch(Title, WantTitle)) {
            continue;
        }
        if (Artist.find(WantArtist) == std::string::npos) {
            continue; // the artist must appear in theirs ("A, B" or "A feat. B" still match A)
        }
        std::int64_t Delta = 0;
        if (Query.DurationMs > 0) {
            const std::optional<std::int64_t> Duration = DurationField(Record);
            if (!Duration) {
                continue;
            }
            Delta = std::llabs(*Duration - Query.DurationMs);
            if (Delta > DurationToleranceMs) {
                continue;
            }
        }
        const bool bSynced = !Detail::Trim(StringField(Record, "syncedLyrics")).empty();
        const bool bPlain = !Detail::Trim(StringField(Record, "plainLyrics")).empty();
        if (!bSynced && !bPlain) {
            continue;
        }
        int Score = bSynced ? (bExactTitle && Artist == WantArtist ? Confidence::LrclibSearchSynced : Confidence::LrclibSearchLooseSynced)
                            : Confidence::LrclibSearchPlain;
        if (Query.DurationMs <= 0 && bSynced) {
            Score -= 10; // no duration to check against: a different cut of the song could be off by seconds
        }
        const bool bBetter = Score > BestScore || (Score == BestScore && bSynced && !bBestSynced) || (Score == BestScore && bSynced == bBestSynced && Delta < BestDelta);
        if (bBetter) {
            Best = &Record;
            BestScore = Score;
            BestDelta = Delta;
            bBestSynced = bSynced;
        }
    }
    if (!Best || BestScore < Confidence::Minimum) {
        return std::nullopt;
    }
    std::optional<Document> Doc = RecordToDocument(*Best, Query);
    if (!Doc) {
        return std::nullopt;
    }
    // The synced text could still fail to parse into stamps; then it is plain-only.
    const int Score = Doc->bSynced ? BestScore : Confidence::LrclibSearchPlain;
    if (Score < Confidence::Minimum) {
        return std::nullopt;
    }
    return ProviderAnswer{.Doc = std::move(*Doc), .Confidence = Score};
}

Result<HttpResponse> LrclibProvider::Get(const std::string& Url, const std::size_t MaxBytes, const std::stop_token& Token) {
    if (!Url.starts_with(Base)) {
        return MakeError(ErrorCode::InvalidArgument, "LRCLIB requests go to lrclib.net only");
    }
    if (!Limiter.Acquire(Token)) {
        return MakeError(ErrorCode::Cancelled, "cancelled while rate-limited");
    }
    HttpRequest Request;
    Request.Url = Url;
    Request.Timeout = std::chrono::seconds(10);
    Request.MaxResponseBytes = MaxBytes;
    Request.MaxRetries = 1;
    Request.bFollowRedirects = false;
    Request.Headers["User-Agent"] = std::format("Unrecorded/{}", EngineVersion);
    Request.Headers["Accept"] = "application/json";
    return Send(Request, Token);
}

Result<std::optional<ProviderAnswer>> LrclibProvider::Fetch(const TrackQuery& Query, const std::stop_token& Token) {
    if (!IsEnabled() || !Send || Query.Title.empty() || Query.Artist.empty()) {
        return std::optional<ProviderAnswer>{};
    }
    if (Query.DurationMs > 0) {
        Result<HttpResponse> Response = Get(BuildGetUrl(Query), MaxGetBytes, Token);
        if (!Response) {
            return std::unexpected(Response.error());
        }
        if (Response->Status == 200) {
            if (std::optional<ProviderAnswer> Answer = ParseGetResponse(Response->Body, Query)) {
                return Answer;
            }
            YTM_LOG(LogLyrics, Debug, "LRCLIB get answered but the record was unusable; searching");
        } else if (Response->Status != 404) {
            return MakeError(ErrorCode::HttpError, "LRCLIB get failed", static_cast<int>(Response->Status));
        }
    }
    Result<HttpResponse> Response = Get(BuildSearchUrl(Query), MaxSearchBytes, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (Response->Status != 200) {
        return MakeError(ErrorCode::HttpError, "LRCLIB search failed", static_cast<int>(Response->Status));
    }
    return ParseSearchResponse(Response->Body, Query);
}

} // namespace unsignedhx::Lyrics
