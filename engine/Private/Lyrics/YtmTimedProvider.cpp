#include "engine/Public/Lyrics/YtmTimedProvider.h"

#include <algorithm>

#include "engine/Private/Lyrics/LyricsText.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/InnerTube/Parsers/Nav.h"
#include "engine/Public/Lyrics/LrcParser.h"

namespace unsignedhx::Lyrics {

namespace {
    using nlohmann::json;

    /** A cue time: a decimal string (what YouTube sends) or a non-negative integer, at most nine digits. */
    std::optional<std::int64_t> ReadCueTime(const json* Node) {
        if (!Node) {
            return std::nullopt;
        }
        if (Node->is_number_unsigned()) {
            return std::min<std::int64_t>(static_cast<std::int64_t>(std::min<std::uint64_t>(Node->get<std::uint64_t>(), 999'999'999)), Limits::MaxTimeMs);
        }
        if (!Node->is_string()) {
            return std::nullopt;
        }
        const std::string& Text = Node->get_ref<const std::string&>();
        if (Text.empty() || Text.size() > 9 || Text.find_first_not_of("0123456789") != std::string::npos) {
            return std::nullopt;
        }
        return std::min<std::int64_t>(std::stoll(Text), Limits::MaxTimeMs); // <= 9 digits: no overflow, no throw
    }
} // namespace

std::optional<Document> ParseYtmTimedLyrics(const json& Response, const std::int64_t TrackDurationMs) {
    const json* Data = Nav::Find(Response, {"contents", "elementRenderer", "newElement", "type", "componentType", "model", "timedLyricsModel", "lyricsData"});
    if (!Data || !Data->is_object()) {
        return std::nullopt;
    }
    const json* Cues = Nav::Find(*Data, {"timedLyricsData"});
    if (!Cues || !Cues->is_array() || Cues->empty()) {
        return std::nullopt;
    }
    // YouTube sometimes answers with lines but no cue ranges at all (seen live 2026-11-26 for a
    // track that had timings earlier the same day): that is an untimed answer, not drift, so the
    // chain moves on (LRCLIB, then plain lyrics) without a warning.
    if (std::none_of(Cues->begin(), Cues->end(), [](const json& Cue) { return Cue.is_object() && Cue.contains("cueRange"); })) {
        YTM_LOG(LogLyrics, Info, "YouTube Music sent lyrics without timings");
        return std::nullopt;
    }
    std::vector<Detail::TimedLine> Lines;
    Lines.reserve(std::min<std::size_t>(Cues->size(), Limits::MaxLines));
    std::size_t Skipped = 0;
    for (const json& Cue : *Cues) {
        if (Lines.size() >= Limits::MaxLines) {
            break;
        }
        const json* Text = Nav::Find(Cue, {"lyricLine"});
        const std::optional<std::int64_t> Start = ReadCueTime(Nav::Find(Cue, {"cueRange", "startTimeMilliseconds"}));
        if (!Text || !Text->is_string() || !Start) {
            ++Skipped;
            continue;
        }
        Detail::TimedLine Entry;
        Entry.StartMs = *Start;
        Entry.Text = std::string(Detail::Trim(Detail::SanitizeText(Text->get_ref<const std::string&>(), Limits::MaxLineBytes)));
        Entry.bMarker = Detail::IsInstrumentalText(Entry.Text);
        if (const std::optional<std::int64_t> End = ReadCueTime(Nav::Find(Cue, {"cueRange", "endTimeMilliseconds"})); End && *End >= *Start) {
            Entry.ExplicitEndMs = End;
        }
        Lines.push_back(std::move(Entry));
    }
    if (Skipped > 0) {
        Nav::ReportDrift("TimedLyrics.cue", std::to_string(Skipped) + " cues without text or start time");
    }
    Document Doc = Detail::AssembleTimed(std::move(Lines), TrackDurationMs);
    if (Doc.Lines.empty()) {
        return std::nullopt;
    }
    if (const json* Message = Nav::Find(*Data, {"sourceMessage"}); Message && Message->is_string()) {
        Doc.Attribution = std::string(Detail::Trim(Detail::SanitizeText(Message->get_ref<const std::string&>(), 200)));
    }
    Doc.Origin = Source::YtmTimed;
    return Doc;
}

YtmTimedProvider::YtmTimedProvider(FetchFn InFetch) : FetchTimed(std::move(InFetch)) {}

bool YtmTimedProvider::IsLyricsBrowseId(const std::string& Id) {
    return Id.starts_with("MPLYt") && Id.size() <= 64 &&
        Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

Result<std::optional<ProviderAnswer>> YtmTimedProvider::Fetch(const TrackQuery& Query, const std::stop_token& Token) {
    if (Query.LyricsBrowseId.empty() || !FetchTimed) {
        return std::optional<ProviderAnswer>{};
    }
    if (!IsLyricsBrowseId(Query.LyricsBrowseId)) {
        YTM_LOG(LogLyrics, Warning, "ignoring a malformed lyrics browse id");
        return std::optional<ProviderAnswer>{};
    }
    Result<std::optional<Document>> Doc = FetchTimed(Query.LyricsBrowseId, Query.DurationMs, Token);
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (!*Doc) {
        return std::optional<ProviderAnswer>{};
    }
    ProviderAnswer Answer{.Doc = std::move(**Doc), .Confidence = Confidence::YtmTimed};
    Answer.Doc.VideoId = Query.VideoId;
    Answer.Doc.Origin = Source::YtmTimed;
    return Answer;
}

} // namespace unsignedhx::Lyrics
