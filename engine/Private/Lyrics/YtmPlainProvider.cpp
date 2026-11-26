#include "engine/Public/Lyrics/YtmPlainProvider.h"

#include "engine/Private/Lyrics/LyricsText.h"
#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/YtmTimedProvider.h"

namespace unsignedhx::Lyrics {

Document FromPlainLyrics(const Pages::PlainLyrics& Plain) {
    Document Doc = ParsePlain(Plain.Text);
    Doc.Origin = Source::YtmPlain;
    Doc.Attribution = std::string(Detail::Trim(Detail::SanitizeText(Plain.Source, 200)));
    return Doc;
}

YtmPlainProvider::YtmPlainProvider(FetchFn InFetch) : FetchPlain(std::move(InFetch)) {}

Result<std::optional<ProviderAnswer>> YtmPlainProvider::Fetch(const TrackQuery& Query, const std::stop_token& Token) {
    if (!FetchPlain || !YtmTimedProvider::IsLyricsBrowseId(Query.LyricsBrowseId)) {
        return std::optional<ProviderAnswer>{};
    }
    Result<std::optional<Pages::PlainLyrics>> Plain = FetchPlain(Query.LyricsBrowseId, Token);
    if (!Plain) {
        return std::unexpected(Plain.error());
    }
    if (!*Plain) {
        return std::optional<ProviderAnswer>{};
    }
    ProviderAnswer Answer{.Doc = FromPlainLyrics(**Plain), .Confidence = Confidence::YtmPlain};
    if (Answer.Doc.Lines.empty()) {
        return std::optional<ProviderAnswer>{};
    }
    Answer.Doc.VideoId = Query.VideoId;
    return Answer;
}

} // namespace unsignedhx::Lyrics
