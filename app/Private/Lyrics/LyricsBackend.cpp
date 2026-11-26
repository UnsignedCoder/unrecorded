#include "app/Public/Lyrics/LyricsBackend.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "engine/Public/Api/EngineApi.h"

namespace unsignedhx {

namespace {
    /** Gaps shorter than this are not instrumental breaks (matches the engine's verse rule). */
    constexpr std::int64_t GapThresholdMs = 4000;

    /** True when a line has nothing to sing (LRC instrumental markers are empty timed lines). */
    bool IsBlank(const std::string& Text) {
        return std::all_of(Text.begin(), Text.end(), [](const unsigned char C) { return C == ' ' || C == '\t' || C == '\r' || C == '\n'; });
    }

    /** 0..1 of Position between From and To (0 for an empty span). */
    float Fraction(const std::int64_t Position, const std::int64_t From, const std::int64_t To) {
        if (To <= From) {
            return Position >= To ? 1.0f : 0.0f;
        }
        return static_cast<float>(std::clamp(static_cast<double>(Position - From) / static_cast<double>(To - From), 0.0, 1.0));
    }

    /**
     * Stand-in for Lyrics::Locate until the engine's LyricsSync lands: the same binary search
     * the contract describes, so the view (and its screenshots) behave as they will after the merge.
     * TODO(phase8-merge): delete this function; MakeEngineLyricsBackend uses &Lyrics::Locate.
     */
    Lyrics::Cursor TemporaryLocate(const Lyrics::Document& Doc, const std::int64_t PositionMs) {
        Lyrics::Cursor Out;
        if (!Doc.bSynced || Doc.Lines.empty()) {
            return Out;
        }
        const auto Next = std::upper_bound(Doc.Lines.begin(), Doc.Lines.end(), PositionMs,
                                           [](const std::int64_t Pos, const Lyrics::Line& L) { return Pos < L.StartMs; });
        if (Next == Doc.Lines.begin()) {
            const std::int64_t FirstStart = Doc.Lines.front().StartMs;
            if (FirstStart >= GapThresholdMs) {
                Out.bInGap = true;
                Out.GapProgress = Fraction(PositionMs, 0, FirstStart);
            }
            return Out;
        }
        const Lyrics::Line& Active = *(Next - 1);
        Out.LineIndex = static_cast<int>((Next - 1) - Doc.Lines.begin());
        Out.LineProgress = Fraction(PositionMs, Active.StartMs, Active.EndMs);
        if (IsBlank(Active.Text) && Active.EndMs - Active.StartMs >= GapThresholdMs) {
            Out.bInGap = true;
            Out.GapProgress = Out.LineProgress;
        }
        if (!Active.Words.empty()) {
            const auto Word = std::upper_bound(Active.Words.begin(), Active.Words.end(), PositionMs,
                                               [](const std::int64_t Pos, const Lyrics::Word& W) { return Pos < W.StartMs; });
            if (Word != Active.Words.begin()) {
                Out.WordIndex = static_cast<int>((Word - 1) - Active.Words.begin());
                Out.WordProgress = Fraction(PositionMs, (Word - 1)->StartMs, (Word - 1)->EndMs);
            }
        }
        return Out;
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
    // TODO(phase8-merge): Backend.Locate = &Lyrics::Locate;
    Backend.Locate = &TemporaryLocate;
    if (!InEngine) {
        return Backend;
    }
    // TODO(phase8-merge): InEngine->GetSyncedLyrics(VideoId, std::move(Done)); (drop the plain-lyrics conversion)
    Backend.Fetch = [InEngine](const std::string& VideoId, LyricsBackend::FetchDone Done) {
        InEngine->GetLyrics(VideoId, [VideoId, Done = std::move(Done)](Result<std::optional<Pages::PlainLyrics>> R) {
            if (!R) {
                Done(std::unexpected(R.error()));
                return;
            }
            if (!R->has_value()) {
                Done(std::optional<Lyrics::Document>{});
                return;
            }
            Done(std::optional<Lyrics::Document>{PlainLyricsToDocument(VideoId, (*R)->Text, (*R)->Source)});
        });
    };
    // TODO(phase8-merge): InEngine->SetLyricsOffset(VideoId, OffsetMs); (until then the nudge lives only in the view)
    Backend.SetOffset = [](const std::string&, std::int64_t) {};
    // TODO(phase8-merge): return InEngine->GetPlaybackPosition().count(); (the precise audio clock)
    Backend.Clock = [InEngine] { return static_cast<std::int64_t>(InEngine->Playback().GetSnapshot().Position.count()); };
    return Backend;
}

} // namespace unsignedhx
