#include "engine/Public/History/HistoryBackfill.h"

#include <algorithm>
#include <chrono>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"

namespace unsignedhx {

namespace {
    /**
     * Stored text: C0/C1 controls and DEL removed, newlines folded into spaces, cut to Max bytes
     * on a UTF-8 boundary. Display-time sanitising (bidi, zero-width) happens where text leaves
     * the app (MCP tools, the assistant's quoted data), so the stored value stays faithful.
     */
    std::string CleanField(const std::string& Text, const std::size_t Max) {
        std::string Out;
        Out.reserve(std::min(Text.size(), Max));
        for (std::size_t I = 0; I < Text.size(); ++I) {
            const auto Byte = static_cast<unsigned char>(Text[I]);
            if (Byte == '\n' || Byte == '\r' || Byte == '\t') {
                Out += ' ';
                continue;
            }
            if (Byte < 0x20 || Byte == 0x7F) {
                continue;
            }
            // C1 controls are U+0080..U+009F, encoded as C2 80..C2 9F.
            if (Byte == 0xC2 && I + 1 < Text.size()) {
                const auto Next = static_cast<unsigned char>(Text[I + 1]);
                if (Next >= 0x80 && Next <= 0x9F) {
                    ++I;
                    continue;
                }
            }
            Out += static_cast<char>(Byte);
        }
        if (Out.size() > Max) {
            std::size_t Cut = Max;
            while (Cut > 0 && (static_cast<unsigned char>(Out[Cut]) & 0xC0) == 0x80) {
                --Cut; // don't split a multi-byte character
            }
            Out.resize(Cut);
        }
        return Out;
    }

    bool IsVideoId(const std::string& Id) {
        return Id.size() == 11 && std::ranges::all_of(Id, [](const char C) {
                   return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' || C == '_';
               });
    }

    std::int64_t NowUtc() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
} // namespace

HistoryBackfill::HistoryBackfill(HistoryRecorder& InRecorder, PageSource InSource, const int InMaxPages)
    : Recorder(InRecorder), Source(std::move(InSource)), MaxPages(std::clamp(InMaxPages, 1, HardPageCap)) {}

HistoryBackfill::PageSource HistoryBackfill::FromMusicApi(MusicApi& Api) {
    return PageSource{
        .First = [&Api](const std::stop_token& Token) { return Api.GetShelfPage(Pages::BrowseIds::History, {}, Token); },
        .Next = [&Api](const std::string& Continuation, const std::stop_token& Token) { return Api.GetContinuation(Continuation, Token); },
    };
}

std::vector<ImportedHistoryEntry> HistoryBackfill::EntriesFromPage(const ShelfPage& Page, std::string& InOutBucket, const int FirstOrdinal) {
    std::vector<ImportedHistoryEntry> Out;
    int Ordinal = FirstOrdinal;
    for (const Shelf& Section : Page.Shelves) {
        if (!Section.Title.empty()) {
            InOutBucket = CleanField(Section.Title, MaxFieldBytes);
        }
        for (const Track& Song : Section.Tracks) {
            if (!IsVideoId(Song.VideoId)) {
                continue; // podcasts episodes and malformed rows carry no usable id
            }
            std::string Artists;
            for (const ArtistRef& Artist : Song.Artists) {
                if (!Artists.empty()) {
                    Artists += ", ";
                }
                Artists += Artist.Name;
            }
            Out.push_back(ImportedHistoryEntry{.VideoId = Song.VideoId,
                                               .Title = CleanField(Song.Title, MaxFieldBytes),
                                               .Artists = CleanField(Artists, MaxFieldBytes),
                                               .Album = CleanField(Song.Album.Name, MaxFieldBytes),
                                               .Bucket = InOutBucket.empty() ? std::string("Earlier") : InOutBucket,
                                               .Ordinal = Ordinal++});
        }
    }
    return Out;
}

std::string HistoryBackfill::NextTokenOf(const ShelfPage& Page) {
    if (!Page.ContinuationToken.empty()) {
        return Page.ContinuationToken;
    }
    return Page.Shelves.empty() ? std::string{} : Page.Shelves.back().ContinuationToken;
}

Result<BackfillProgress> HistoryBackfill::Run(const std::stop_token& Token) {
    BackfillProgress Progress = Recorder.GetBackfillProgress();
    if (Progress.State == BackfillState::Done) {
        return MakeError(ErrorCode::InvalidState, "the YouTube Music history import already ran");
    }
    if (!Source.First || !Source.Next) {
        return MakeError(ErrorCode::InvalidArgument, "history import needs a page source");
    }
    bool bRestartedOnce = false;
    YTM_LOG(LogLibrary, Info, "History import: {} (page {} of at most {})", Progress.State == BackfillState::InProgress ? "resuming" : "starting",
            Progress.PagesFetched + 1, MaxPages);

    // One request per iteration, strictly sequential: the RateLimiter inside MusicApi paces them.
    while (true) {
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "history import cancelled");
        }
        const bool bFirstPage = Progress.NextContinuation.empty();
        if (Progress.PagesFetched >= MaxPages) {
            // A resumed run (or a restart) already used the budget: finish without another request.
            Progress.State = BackfillState::Done;
            Progress.bHitPageCap = true;
            Progress.NextContinuation.clear();
            Progress.FinishedAtUtc = NowUtc();
            if (Result<int> Stored = Recorder.StoreImportedPage({}, Progress); !Stored) {
                return std::unexpected(Stored.error());
            }
            break;
        }
        Result<ShelfPage> Page = bFirstPage ? Source.First(Token) : Source.Next(Progress.NextContinuation, Token);
        if (!Page) {
            if (Page.error().Code == ErrorCode::Cancelled) {
                return std::unexpected(Page.error());
            }
            if (!bFirstPage && !bRestartedOnce && Progress.PagesFetched > 0 && Progress.State == BackfillState::InProgress) {
                // A resumed continuation can be stale (they expire). Start over once: stored rows
                // are skipped by their (video, section) key, so nothing is doubled.
                YTM_LOG(LogLibrary, Info, "History import: stored continuation rejected ({}); restarting from the first page", Page.error().ToString());
                bRestartedOnce = true;
                Progress.NextContinuation.clear();
                Progress.LastBucket.clear();
                continue;
            }
            return std::unexpected(Page.error());
        }

        std::string Bucket = bFirstPage ? std::string{} : Progress.LastBucket;
        // Ordinals follow on from what is stored; after a restart they keep counting up (only the order matters).
        const std::vector<ImportedHistoryEntry> Rows = EntriesFromPage(*Page, Bucket, Progress.RowsImported);
        BackfillProgress After = Progress;
        After.State = BackfillState::InProgress;
        // Counts every page fetched across runs and restarts, so the cap bounds the total requests.
        After.PagesFetched = Progress.PagesFetched + 1;
        After.NextContinuation = NextTokenOf(*Page);
        After.LastBucket = Bucket;
        const bool bEnd = After.NextContinuation.empty();
        const bool bCapped = !bEnd && After.PagesFetched >= MaxPages;
        if (bEnd || bCapped) {
            After.State = BackfillState::Done;
            After.bHitPageCap = bCapped;
            After.NextContinuation.clear();
            After.FinishedAtUtc = NowUtc();
        }
        Result<int> Stored = Recorder.StoreImportedPage(Rows, After);
        if (!Stored) {
            return std::unexpected(Stored.error());
        }
        After.RowsImported += *Stored;
        Progress = std::move(After);
        if (Progress.State == BackfillState::Done) {
            break;
        }
    }
    YTM_LOG(LogLibrary, Info, "History import done: {} rows from {} pages{}", Progress.RowsImported, Progress.PagesFetched,
            Progress.bHitPageCap ? " (page cap reached)" : "");
    return Progress;
}

} // namespace unsignedhx
