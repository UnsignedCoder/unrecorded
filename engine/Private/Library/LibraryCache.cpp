#include "engine/Public/Library/LibraryCache.h"

#include <chrono>
#include <fstream>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SchemaValidator.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "generated/MetadataSchema.h"

namespace unsignedhx {

namespace {
    std::int64_t NowUnix() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    Card CardFromJson(const nlohmann::json& J) {
        Card C;
        C.Title = J.value("title", "");
        C.Subtitle = J.value("subtitle", "");
        C.BrowseId = J.value("browse_id", "");
        C.BrowseParams = J.value("browse_params", "");
        C.VideoId = J.value("video_id", "");
        C.PlaylistId = J.value("playlist_id", "");
        C.ThumbnailUrl = J.value("thumbnail_url", "");
        C.Year = J.value("year", "");
        C.bExplicit = J.value("explicit", false);
        static const std::unordered_map<std::string, ItemKind> Kinds = {
            {"song", ItemKind::Song}, {"video", ItemKind::Video}, {"album", ItemKind::Album}, {"single", ItemKind::Single},
            {"playlist", ItemKind::Playlist}, {"artist", ItemKind::Artist}, {"podcast", ItemKind::Podcast}, {"episode", ItemKind::Episode},
            {"mood", ItemKind::Mood}};
        if (const auto It = Kinds.find(J.value("kind", "")); It != Kinds.end()) {
            C.Kind = It->second;
        }
        if (J.contains("artists") && J["artists"].is_array()) {
            for (const auto& A : J["artists"]) {
                C.Artists.push_back({A.value("id", ""), A.value("name", "")});
            }
        }
        return C;
    }

    std::vector<Card> CardsFrom(const nlohmann::json& J, const char* Key) {
        std::vector<Card> Out;
        if (J.contains(Key) && J[Key].is_array()) {
            for (const auto& Row : J[Key]) {
                Out.push_back(CardFromJson(Row));
            }
        }
        return Out;
    }

    nlohmann::json CardsJson(const std::vector<Card>& Cards) {
        nlohmann::json A = nlohmann::json::array();
        for (const Card& C : Cards) {
            A.push_back(ToJson(C));
        }
        return A;
    }

    /** MusicApi-backed source: shelf pages with continuations flattened to cards. */
    class MusicApiLibrarySource final : public ILibrarySource {
    public:
        explicit MusicApiLibrarySource(MusicApi& InApi) : Api(InApi) {}

        Result<std::vector<Card>> GetLibraryPlaylists(const std::stop_token& Token) override { return Cards(Pages::BrowseIds::LibraryPlaylists, Token); }
        Result<Playlist> GetPlaylist(const std::string& Id, const std::stop_token& Token) override { return Api.GetPlaylist(Id, 10'000, Token); }
        Result<std::vector<Card>> GetLibraryAlbums(const std::stop_token& Token) override { return Cards(Pages::BrowseIds::LibraryAlbums, Token); }
        Result<std::vector<Card>> GetLibraryArtists(const std::stop_token& Token) override { return Cards(Pages::BrowseIds::LibraryArtists, Token); }
        Result<std::vector<Card>> GetLibrarySubscriptions(const std::stop_token& Token) override { return Cards(Pages::BrowseIds::LibrarySubscriptions, Token); }

    private:
        Result<std::vector<Card>> Cards(const char* BrowseId, const std::stop_token& Token) {
            Result<ShelfPage> Page = Api.GetShelfPage(BrowseId, {}, Token);
            if (!Page) {
                return std::unexpected(Page.error());
            }
            std::vector<Card> Out;
            std::string Continuation;
            for (const Shelf& S : Page->Shelves) {
                Out.insert(Out.end(), S.Cards.begin(), S.Cards.end());
                if (!S.ContinuationToken.empty()) { Continuation = S.ContinuationToken; }
            }
            for (int Guard = 0; !Continuation.empty() && Guard < 200 && !Token.stop_requested(); ++Guard) {
                Result<ShelfPage> More = Api.GetContinuation(Continuation, Token);
                if (!More) {
                    break;
                }
                Continuation = More->ContinuationToken;
                for (const Shelf& S : More->Shelves) {
                    Out.insert(Out.end(), S.Cards.begin(), S.Cards.end());
                    if (Continuation.empty()) { Continuation = S.ContinuationToken; }
                }
            }
            return Out;
        }
        MusicApi& Api;
    };
} // namespace

const nlohmann::json& GetMetadataSchema() {
    static const nlohmann::json Schema = nlohmann::json::parse(EmbeddedMetadataSchema);
    return Schema;
}

std::unique_ptr<ILibrarySource> MakeMusicApiLibrarySource(MusicApi& Api) {
    return std::make_unique<MusicApiLibrarySource>(Api);
}

nlohmann::json LibrarySnapshot::ToJson() const {
    nlohmann::json Lists = nlohmann::json::array();
    for (const Playlist& P : Playlists) {
        nlohmann::json J = unsignedhx::ToJson(P);
        J.erase("continuation");
        Lists.push_back(std::move(J));
    }
    return {{"schema_version", SchemaVersion}, {"fetched_at", FetchedAtUnix}, {"playlists", Lists},
            {"albums", CardsJson(Albums)},    {"artists", CardsJson(Artists)},   {"subscriptions", CardsJson(Subscriptions)}};
}

Result<LibrarySnapshot> LibrarySnapshot::FromJson(const nlohmann::json& Json) {
    static const Result<SchemaValidator> Validator = SchemaValidator::Create(GetMetadataSchema());
    if (!Validator) {
        return std::unexpected(Validator.error());
    }
    if (Result<void> Valid = Validator->Validate(Json); !Valid) {
        return std::unexpected(Valid.error());
    }
    LibrarySnapshot S;
    S.SchemaVersion = Json.value("schema_version", 1);
    S.FetchedAtUnix = Json.value("fetched_at", std::int64_t{0});
    for (const auto& P : Json["playlists"]) {
        Playlist List;
        List.Id = P.value("playlist_id", "");
        List.Title = P.value("title", "");
        List.Description = P.value("description", "");
        List.Author = P.value("author", "");
        List.Privacy = P.value("privacy", "");
        List.TrackCount = P.value("track_count", 0);
        List.ThumbnailUrl = P.value("thumbnail_url", "");
        List.bOwned = P.value("owned", false);
        for (const auto& T : P["tracks"]) {
            List.Tracks.push_back(TrackFromJson(T));
        }
        S.Playlists.push_back(std::move(List));
    }
    S.Albums = CardsFrom(Json, "albums");
    S.Artists = CardsFrom(Json, "artists");
    S.Subscriptions = CardsFrom(Json, "subscriptions");
    return S;
}

const Playlist* LibrarySnapshot::FindPlaylist(std::string_view Id) const {
    if (Id.starts_with("VL")) {
        Id.remove_prefix(2);
    }
    for (const Playlist& P : Playlists) {
        if (P.Id == Id) {
            return &P;
        }
    }
    return nullptr;
}

LibraryCacheManager::LibraryCacheManager(std::filesystem::path InMetadataFile)
    : MetadataFile(std::move(InMetadataFile)), Current(std::make_shared<const LibrarySnapshot>()) {}

std::shared_ptr<const LibrarySnapshot> LibraryCacheManager::GetLibrary() const {
    std::scoped_lock Lock(Mutex);
    return Current;
}

void LibraryCacheManager::SetUpdatedCallback(UpdatedCallback Callback) {
    std::scoped_lock Lock(Mutex);
    OnUpdated = std::move(Callback);
}

void LibraryCacheManager::Rebind(std::filesystem::path InMetadataFile) {
    std::scoped_lock Lock(Mutex);
    MetadataFile = std::move(InMetadataFile);
    Current = std::make_shared<const LibrarySnapshot>();
    CurrentChecksum.clear();
    ++Epoch;
}

std::uint64_t LibraryCacheManager::GetEpoch() const {
    std::scoped_lock Lock(Mutex);
    return Epoch;
}

Result<void> LibraryCacheManager::LoadFromDisk() {
    std::filesystem::path Source;
    std::uint64_t StartEpoch = 0;
    {
        std::scoped_lock Lock(Mutex);
        Source = MetadataFile;
        StartEpoch = Epoch;
    }
    std::ifstream File(Source, std::ios::binary);
    if (!File) {
        return MakeError(ErrorCode::NotFound, "no cached library yet");
    }
    const std::string Text((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    Result<nlohmann::json> Json = ParseJson(Text);
    if (!Json) {
        return std::unexpected(Json.error());
    }
    Result<LibrarySnapshot> Snapshot = LibrarySnapshot::FromJson(*Json);
    if (!Snapshot) {
        YTM_LOG(LogLibrary, Warning, "Cached library rejected: {}", Snapshot.error().ToString());
        return std::unexpected(Snapshot.error());
    }
    std::scoped_lock Lock(Mutex);
    if (Epoch != StartEpoch) {
        return MakeError(ErrorCode::Cancelled, "the account changed while the library was loading");
    }
    Current = std::make_shared<const LibrarySnapshot>(std::move(*Snapshot));
    CurrentChecksum = Hash::ToHex(Hash::Sha256(Text));
    YTM_LOG(LogLibrary, Info, "Warm start: {} playlists from cache", Current->Playlists.size());
    return {};
}

Result<bool> LibraryCacheManager::Publish(LibrarySnapshot Snapshot, const std::optional<std::uint64_t> ExpectedEpoch) {
    const nlohmann::json Json = Snapshot.ToJson();
    // Validate what we're about to write: never persist something we couldn't read back.
    if (Result<LibrarySnapshot> Check = LibrarySnapshot::FromJson(Json); !Check) {
        return std::unexpected(Check.error());
    }
    // Checksum ignores fetched_at so an unchanged library doesn't re-render the UI.
    nlohmann::json Comparable = Json;
    Comparable["fetched_at"] = 0;
    const std::string Checksum = Hash::ToHex(Hash::Sha256(Comparable.dump()));
    UpdatedCallback Callback;
    std::shared_ptr<const LibrarySnapshot> Published;
    {
        std::scoped_lock Lock(Mutex);
        if (ExpectedEpoch && *ExpectedEpoch != Epoch) {
            return MakeError(ErrorCode::Cancelled, "the account changed during the library sync; result dropped");
        }
        if (Checksum == CurrentChecksum) {
            return false;
        }
        std::filesystem::path Temp = MetadataFile;
        Temp += ".tmp";
        std::error_code Ec;
        std::filesystem::create_directories(MetadataFile.parent_path(), Ec);
        {
            std::ofstream File(Temp, std::ios::binary | std::ios::trunc);
            File << Json.dump();
            if (!File) {
                return MakeError(ErrorCode::IoError, "metadata write failed");
            }
        }
        std::filesystem::rename(Temp, MetadataFile, Ec);
        if (Ec) {
            return MakeError(ErrorCode::IoError, "metadata rename failed");
        }
        Current = std::make_shared<const LibrarySnapshot>(std::move(Snapshot));
        CurrentChecksum = Checksum;
        Published = Current;
        Callback = OnUpdated;
    }
    if (Callback) {
        Callback(Published);
    }
    return true;
}

SyncService::SyncService(ILibrarySource& InSource, LibraryCacheManager& InCache) : Source(InSource), Cache(InCache) {}

Result<int> SyncService::RunOnce(const std::stop_token& Token, const ProgressCallback& OnProgress) {
    const auto Report = [&](std::string Stage, const int Done, const int Total) {
        if (OnProgress) {
            OnProgress({std::move(Stage), Done, Total});
        }
    };
    const std::uint64_t StartEpoch = Cache.GetEpoch(); // read before the snapshot: a Rebind in between still fails the publish
    const std::shared_ptr<const LibrarySnapshot> Previous = Cache.GetLibrary();
    LibrarySnapshot Next;
    Next.FetchedAtUnix = NowUnix();
    int Fetched = 0;

    Report("liked songs", 0, 1);
    Result<Playlist> Liked = Source.GetPlaylist("LM", Token);
    if (!Liked) {
        return std::unexpected(Liked.error());
    }
    Liked->Id = "LM";
    Next.Playlists.push_back(std::move(*Liked));
    ++Fetched;

    Result<std::vector<Card>> Lists = Source.GetLibraryPlaylists(Token);
    if (!Lists) {
        return std::unexpected(Lists.error());
    }
    int Done = 0;
    for (const Card& C : *Lists) {
        if (Token.stop_requested()) {
            return MakeError(ErrorCode::Cancelled, "sync cancelled");
        }
        Report("playlists", Done++, static_cast<int>(Lists->size()));
        std::string Id = C.BrowseId.starts_with("VL") ? C.BrowseId.substr(2) : C.BrowseId;
        if (Id.empty() || Id == "LM" || Id == "SE") {
            continue; // liked songs already done; "SE" = episodes for later (podcasts, out of scope)
        }
        // Incremental: reuse the previous copy when title and count are unchanged.
        const Playlist* Old = Previous->FindPlaylist(Id);
        const int ListedCount = [&] {
            int N = 0;
            for (const char Ch : C.Subtitle) {
                if (Ch >= '0' && Ch <= '9') { N = N * 10 + (Ch - '0'); } else if (N > 0 && Ch != ',') { break; }
            }
            return N;
        }();
        // The old copy must also be whole: copies synced before 2026-11-26 stopped at 100 tracks
        // (the continuation token had moved) while carrying the listed count. A few missing
        // tracks (unavailable ones YTM counts but doesn't list) are tolerated.
        const auto Missing = Old ? static_cast<long long>(ListedCount) - static_cast<long long>(Old->Tracks.size()) : 0;
        const bool bOldWhole = Missing <= std::max(2LL, static_cast<long long>(ListedCount) / 50);
        if (Old && Old->Title == C.Title && ListedCount > 0 && Old->TrackCount == ListedCount && bOldWhole) {
            Next.Playlists.push_back(*Old);
            continue;
        }
        Result<Playlist> Full = Source.GetPlaylist(Id, Token);
        if (!Full) {
            YTM_LOG(LogLibrary, Warning, "Skipping playlist sync ({}); keeping old copy if any", Full.error().ToString());
            if (Old) {
                Next.Playlists.push_back(*Old);
            }
            continue;
        }
        Full->Id = Id;
        if (ListedCount > 0) {
            Full->TrackCount = ListedCount;
        }
        Next.Playlists.push_back(std::move(*Full));
        ++Fetched;
    }

    Report("albums, artists, subscriptions", 0, 3);
    if (auto Albums = Source.GetLibraryAlbums(Token); Albums) { Next.Albums = std::move(*Albums); }
    if (auto Artists = Source.GetLibraryArtists(Token); Artists) { Next.Artists = std::move(*Artists); }
    if (auto Subs = Source.GetLibrarySubscriptions(Token); Subs) { Next.Subscriptions = std::move(*Subs); }

    if (Result<bool> Published = Cache.Publish(std::move(Next), StartEpoch); !Published) {
        return std::unexpected(Published.error());
    }
    Report("done", 1, 1);
    YTM_LOG(LogLibrary, Info, "Library sync complete: {} playlists fetched", Fetched);
    return Fetched;
}

} // namespace unsignedhx
