#include "engine/Public/Lyrics/LyricsService.h"

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx::Lyrics {

LyricsService::LyricsService(LyricsCache& InCache, LyricsOffsetStore& InOffsets, std::vector<ILyricsProvider*> InChain)
    : Cache(InCache), Offsets(InOffsets), Chain(std::move(InChain)) {}

Result<std::optional<ProviderAnswer>> LyricsService::RunChain(const std::vector<ILyricsProvider*>& Chain, const TrackQuery& Query, const std::stop_token& Token) {
    std::optional<ProviderAnswer> Best;
    std::optional<Error> LastError;
    for (ILyricsProvider* Provider : Chain) {
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "lyrics lookup cancelled");
        }
        if (!Provider) {
            continue;
        }
        Result<std::optional<ProviderAnswer>> Answer = Provider->Fetch(Query, Token);
        if (!Answer) {
            YTM_LOG(LogLyrics, Warning, "{} failed: {}", Provider->GetName(), Answer.error().ToString());
            LastError = Answer.error();
            continue;
        }
        if (!*Answer) {
            YTM_LOG(LogLyrics, Debug, "{}: nothing", Provider->GetName());
            continue;
        }
        const int Score = (*Answer)->Confidence;
        YTM_LOG(LogLyrics, Debug, "{}: {} lines, synced {}, confidence {}", Provider->GetName(), (*Answer)->Doc.Lines.size(), (*Answer)->Doc.bSynced, Score);
        if (Score < Confidence::Minimum) {
            continue;
        }
        if (Score >= Confidence::AcceptAtOnce) {
            return std::move(*Answer);
        }
        if (!Best || Score > Best->Confidence) {
            Best = std::move(*Answer);
        }
    }
    if (Best) {
        return Best;
    }
    if (LastError) {
        return std::unexpected(*LastError);
    }
    return std::optional<ProviderAnswer>{};
}

Result<std::optional<Document>> LyricsService::Get(const std::string& VideoId, const DescribeFn& Describe, const std::stop_token& Token) {
    if (!LyricsCache::IsValidVideoId(VideoId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    std::call_once(PruneOnce, [this] { Cache.Prune(); });
    const auto WithOffset = [&](std::optional<Document> Doc) -> std::optional<Document> {
        if (Doc) {
            Doc->VideoId = VideoId;
            Doc->OffsetMs = Offsets.Get(VideoId);
        }
        return Doc;
    };

    // Wait while another worker runs the chain for this track, then claim it.
    {
        std::unique_lock Lock(InFlightMutex);
        if (!InFlightCv.wait(Lock, Token, [&] { return !InFlight.contains(VideoId); })) {
            return MakeError(ErrorCode::Cancelled, "lyrics lookup cancelled");
        }
        InFlight.insert(VideoId);
    }
    struct Release {
        LyricsService& Self;
        const std::string& Id;
        ~Release() {
            {
                std::scoped_lock Lock(Self.InFlightMutex);
                Self.InFlight.erase(Id);
            }
            Self.InFlightCv.notify_all();
        }
    } Releaser{*this, VideoId};

    if (Result<std::optional<LyricsCache::Entry>> Hit = Cache.Load(VideoId); Hit && *Hit) {
        return WithOffset(std::move((*Hit)->Doc));
    }
    if (!Describe) {
        return MakeError(ErrorCode::InvalidState, "no way to describe the track");
    }
    Result<TrackQuery> Query = Describe(Token);
    if (!Query) {
        return std::unexpected(Query.error());
    }
    Query->VideoId = VideoId;
    Result<std::optional<ProviderAnswer>> Answer = RunChain(Chain, *Query, Token);
    if (!Answer) {
        return std::unexpected(Answer.error()); // nothing cached: a failure is retried next time
    }
    std::optional<Document> Doc;
    if (*Answer) {
        Doc = std::move((*Answer)->Doc);
        Doc->OffsetMs = 0;
    }
    if (Result<void> Stored = Cache.Store(VideoId, Doc); !Stored) {
        YTM_LOG(LogLyrics, Warning, "could not cache lyrics: {}", Stored.error().ToString());
    }
    return WithOffset(std::move(Doc));
}

Result<std::int64_t> LyricsService::SetOffset(const std::string& VideoId, const std::int64_t OffsetMs) {
    return Offsets.Set(VideoId, OffsetMs);
}

} // namespace unsignedhx::Lyrics
