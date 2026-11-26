#include "app/Public/Lyrics/LyricsBackend.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "engine/Public/Api/EngineApi.h"

namespace unsignedhx {

namespace {
    /** True when a line has nothing to sing (LRC instrumental markers are empty timed lines). */
    bool IsBlank(const std::string& Text) {
        return std::all_of(Text.begin(), Text.end(), [](const unsigned char C) { return C == ' ' || C == '\t' || C == '\r' || C == '\n'; });
    }

} // namespace

Lyrics::Document PlainLyricsToDocument(const std::string& VideoId, const std::string& Text, const std::string& Attribution) {
    Lyrics::Document Doc;
    Doc.VideoId = VideoId;
    Doc.Origin = Lyrics::Source::YtmPlain;
    Doc.Attribution = Attribution;
    int Verse = 0;
    bool bPendingBreak = false;
    std::string_view Rest(Text);
    while (!Rest.empty()) {
        const std::size_t End = Rest.find('\n');
        std::string_view Row = Rest.substr(0, End);
        Rest = End == std::string_view::npos ? std::string_view{} : Rest.substr(End + 1);
        if (!Row.empty() && Row.back() == '\r') {
            Row.remove_suffix(1);
        }
        if (IsBlank(std::string(Row))) {
            bPendingBreak = !Doc.Lines.empty();
            continue;
        }
        if (bPendingBreak) {
            ++Verse;
            bPendingBreak = false;
        }
        Lyrics::Line Line;
        Line.Text = std::string(Row);
        Line.Verse = Verse;
        Doc.Lines.push_back(std::move(Line));
    }
    return Doc;
}

LyricsBackend MakeEngineLyricsBackend(Engine* InEngine) {
    LyricsBackend Backend;
    Backend.Locate = &Lyrics::Locate;
    if (!InEngine) {
        return Backend;
    }
    // The provider chain (YTM timed, LRCLIB, YTM plain) with the cache and the stored nudge.
    Backend.Fetch = [InEngine](const std::string& VideoId, LyricsBackend::FetchDone Done) { InEngine->GetSyncedLyrics(VideoId, std::move(Done)); };
    Backend.SetOffset = [InEngine](const std::string& VideoId, const std::int64_t OffsetMs) { InEngine->SetLyricsOffset(VideoId, OffsetMs); };
    // The native player's sample clock, lock-free (about 1 Hz on the fallback player).
    Backend.Clock = [InEngine] { return static_cast<std::int64_t>(InEngine->GetPlaybackPosition().count()); };
    return Backend;
}

} // namespace unsignedhx
