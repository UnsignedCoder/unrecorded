#include "engine/Public/Library/LibraryCache.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <limits>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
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

    // CardFromJson (Models.h) reads every field type-checked.
    std::vector<Card> CardsFrom(const nlohmann::json& J, const char* Key) {
        std::vector<Card> Out;
        if (J.contains(Key) && J[Key].is_array()) {
            for (const auto& Row : J[Key]) {
                Out.push_back(CardFromJson(Row));
            }
        }
        return Out;
    }

    /**
     * Checksum of a snapshot's JSON without fetched_at, so an unchanged library doesn't re-render
     * the UI. The warm start and Publish must both use it, on JSON from LibrarySnapshot::ToJson,
     * or the first sync of a session never matches (ADR-0235).
     */
    std::string ComparableChecksum(nlohmann::json Json) {
        Json["fetched_at"] = 0;
        return Hash::ToHex(Hash::Sha256(Json.dump()));
    }

    /** Key's string, or "" when missing or not a string. */
    std::string TextField(const nlohmann::json& Object, const char* Key) {
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_string() ? It->get<std::string>() : std::string();
    }

    /** Key's boolean, or Default when missing or not a boolean. */
    bool FlagField(const nlohmann::json& Object, const char* Key, const bool bDefault) {
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_boolean() ? It->get<bool>() : bDefault;
    }

    /** Key's integer in [0, Max], or Default when missing, not an integer or out of range. */
    std::int64_t IntField(const nlohmann::json& Object, const char* Key, const std::int64_t Default,
                          const std::int64_t Max = std::numeric_limits<int>::max()) {
        const auto It = Object.find(Key);
        if (It == Object.end() || !It->is_number_integer()) {
            return Default;
        }
        if (It->is_number_unsigned()) {
            const std::uint64_t Value = It->get<std::uint64_t>();
            return Value <= static_cast<std::uint64_t>(Max) ? static_cast<std::int64_t>(Value) : Default;
        }
        const std::int64_t Value = It->get<std::int64_t>();
        return Value >= 0 && Value <= Max ? Value : Default;
    }

    /** Key's array, or an empty one when missing or not an array. */
    const nlohmann::json& ArrayField(const nlohmann::json& Object, const char* Key) {
        static const nlohmann::json Empty = nlohmann::json::array();
        const auto It = Object.find(Key);
        return It != Object.end() && It->is_array() ? *It : Empty;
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
        Result<Playlist> GetPlaylistHead(const std::string& Id, const std::stop_token& Token) override { return Api.GetPlaylistFirstPage(Id, Token); }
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
    // Type-checked reads (ADR-0236): the schema leaves description, author, privacy and
    // thumbnail_url untyped, and json::value() throws on a wrong type, which nothing above
    // catches. A field of the wrong type reads as missing.
    S.SchemaVersion = static_cast<int>(IntField(Json, "schema_version", 1));
    S.FetchedAtUnix = IntField(Json, "fetched_at", 0, std::numeric_limits<std::int64_t>::max());
    for (const auto& P : ArrayField(Json, "playlists")) {
        if (!P.is_object()) {
            continue;
        }
        Playlist List;
        List.Id = TextField(P, "playlist_id");
        List.Title = TextField(P, "title");
        List.Description = TextField(P, "description");
        List.Author = TextField(P, "author");
        List.Privacy = TextField(P, "privacy");
        List.TrackCount = static_cast<int>(IntField(P, "track_count", 0));
        List.ThumbnailUrl = TextField(P, "thumbnail_url");
        List.bOwned = FlagField(P, "owned", false);
        for (const auto& T : ArrayField(P, "tracks")) {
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

void LibraryCacheManager::SetFileWriterForTests(FileWriter InWriter) {
    std::scoped_lock Lock(Mutex);
    Writer = std::move(InWriter);
}

void LibraryCacheManager::Rebind(std::filesystem::path InMetadataFile) {
    // Waits for a write in progress: once Rebind returns, nothing lands in the previous
    // identity's file (its files may be deleted next, RemoveAccount). Readers never wait.
    std::scoped_lock Write(WriteMutex);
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
    std::scoped_lock Write(WriteMutex); // a Publish can't replace the file mid-read or be overwritten by this older copy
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
    // The same checksum Publish computes (not a hash of the file's text, which includes fetched_at).
    const std::string Checksum = ComparableChecksum(Snapshot->ToJson());
    std::scoped_lock Lock(Mutex);
    if (Epoch != StartEpoch) {
        return MakeError(ErrorCode::Cancelled, "the account changed while the library was loading");
    }
    Current = std::make_shared<const LibrarySnapshot>(std::move(*Snapshot));
    CurrentChecksum = Checksum;
    YTM_LOG(LogLibrary, Info, "Warm start: {} playlists from cache", Current->Playlists.size());
    return {};
}

Result<bool> LibraryCacheManager::Publish(LibrarySnapshot Snapshot, const std::optional<std::uint64_t> ExpectedEpoch) {
    std::scoped_lock Write(WriteMutex);
    return PublishLocked(std::move(Snapshot), ExpectedEpoch);
}

Result<bool> LibraryCacheManager::Update(const std::function<bool(LibrarySnapshot&)>& Edit, const std::optional<std::uint64_t> ExpectedEpoch) {
    std::scoped_lock Write(WriteMutex);
    LibrarySnapshot Copy = *GetLibrary();
    if (!Edit(Copy)) {
        return false;
    }
    return PublishLocked(std::move(Copy), ExpectedEpoch);
}

Result<bool> LibraryCacheManager::PublishLocked(LibrarySnapshot Snapshot, const std::optional<std::uint64_t> ExpectedEpoch) {
    const nlohmann::json Json = Snapshot.ToJson();
    // Validate what we're about to write: never persist something we couldn't read back.
    if (Result<LibrarySnapshot> Check = LibrarySnapshot::FromJson(Json); !Check) {
        return std::unexpected(Check.error());
    }
    const std::string Checksum = ComparableChecksum(Json);
    std::filesystem::path Target;
    FileWriter Write;
    {
        std::scoped_lock Lock(Mutex);
        if (ExpectedEpoch && *ExpectedEpoch != Epoch) {
            return MakeError(ErrorCode::Cancelled, "the account changed during the library sync; result dropped");
        }
        if (Checksum == CurrentChecksum) {
            return false;
        }
        Target = MetadataFile;
        Write = Writer;
    }
    // The disk write runs without Mutex, so GetLibrary (the GUI thread) never waits for the disk
    // (ADR-0235). The caller holds WriteMutex, which Rebind and LoadFromDisk take as well, so
    // the epoch and the target file can't change until this publish is done.
    std::error_code Ec;
    std::filesystem::create_directories(Target.parent_path(), Ec);
    // Durable, link-safe replace (SafeFs rules, M0-10).
    const std::string Text = Json.dump();
    const std::span<const std::uint8_t> Bytes(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size());
    if (Result<void> Written = Write ? Write(Target, Bytes) : WriteFileAtomic(Target, Bytes); !Written) {
        return MakeError(ErrorCode::IoError, "metadata write failed: " + Written.error().Message);
    }
    UpdatedCallback Callback;
    std::shared_ptr<const LibrarySnapshot> Published = std::make_shared<const LibrarySnapshot>(std::move(Snapshot));
    {
        std::scoped_lock Lock(Mutex);
        Current = Published;
        CurrentChecksum = Checksum;
        Callback = OnUpdated;
    }
    if (Callback) {
        Callback(Published);
    }
    return true;
}

SyncService::SyncService(ILibrarySource& InSource, LibraryCacheManager& InCache) : Source(InSource), Cache(InCache) {}

int SyncService::ListedTrackCount(const std::string& Subtitle) {
    int N = 0;
    for (const char Ch : Subtitle) {
        if (Ch >= '0' && Ch <= '9') {
            N = N * 10 + (Ch - '0');
        } else if (N > 0 && Ch != ',') {
            break;
        }
    }
    return N;
}

namespace {
    /** YTM counts a few unavailable tracks it doesn't list: a copy this close to its count is whole. */
    bool IsWhole(const Playlist& P) {
        const auto Missing = static_cast<long long>(P.TrackCount) - static_cast<long long>(P.Tracks.size());
        return Missing <= std::max(2LL, static_cast<long long>(P.TrackCount) / 50);
    }

    /** Playlist ids as the library stores them (no "VL"). */
    std::string BareId(const std::string& Id) {
        return Id.starts_with("VL") ? Id.substr(2) : Id;
    }

    /** Puts P into the snapshot: replaces the copy with its id, or adds it (liked songs first, a new playlist right after them). */
    void Upsert(LibrarySnapshot& S, Playlist P) {
        for (Playlist& Existing : S.Playlists) {
            if (Existing.Id == P.Id) {
                Existing = std::move(P);
                return;
            }
        }
        const bool bLiked = P.Id == "LM";
        const auto At = bLiked || S.Playlists.empty() || S.Playlists.front().Id != "LM" ? S.Playlists.begin() : S.Playlists.begin() + 1;
        S.Playlists.insert(At, std::move(P));
    }

    /** Same entry (video and playlist-entry id). */
    bool SameEntry(const Track& A, const Track& B) {
        return A.VideoId == B.VideoId && A.SetVideoId == B.SetVideoId;
    }
} // namespace

std::optional<std::vector<Track>> SyncService::SpliceHead(const Playlist& Head, const Playlist* Old) {
    if (!Old || Head.TrackCount <= 0 || Head.Tracks.empty() || !IsWhole(*Old)) {
        return std::nullopt;
    }
    const std::string& Last = Head.Tracks.back().VideoId;
    const auto It = std::ranges::find_if(Old->Tracks, [&Last](const Track& T) { return T.VideoId == Last; });
    if (It == Old->Tracks.end()) {
        return std::nullopt; // the whole first batch is new: more changed than we can see
    }
    std::vector<Track> Spliced = Head.Tracks;
    Spliced.insert(Spliced.end(), std::next(It), Old->Tracks.end());
    // The old copy's gap (counted but unlisted tracks) must stay the same, or something deeper changed.
    const long long OldGap = static_cast<long long>(Old->TrackCount) - static_cast<long long>(Old->Tracks.size());
    if (static_cast<long long>(Spliced.size()) + OldGap != static_cast<long long>(Head.TrackCount)) {
        return std::nullopt;
    }
    return Spliced;
}

Result<Playlist> SyncService::FetchLiked(const Playlist* Old, const std::stop_token& Token, int& Requests) {
    ++Requests;
    Result<Playlist> Head = Source.GetPlaylistHead("LM", Token);
    if (!Head) {
        return std::unexpected(Head.error());
    }
    Head->Id = "LM";
    if (Head->ContinuationToken.empty()) {
        if (Head->TrackCount <= 0) {
            Head->TrackCount = static_cast<int>(Head->Tracks.size());
        }
        return Head; // the first batch is everything
    }
    if (std::optional<std::vector<Track>> Spliced = SpliceHead(*Head, Old)) {
        Head->Tracks = std::move(*Spliced);
        Head->ContinuationToken.clear();
        return Head;
    }
    ++Requests;
    Result<Playlist> Full = Source.GetPlaylist("LM", Token);
    if (Full) {
        Full->Id = "LM";
    }
    return Full;
}

Result<Playlist> SyncService::FetchPlaylist(const std::string& Id, const Playlist* Old, const std::stop_token& Token, int& Requests) {
    ++Requests;
    Result<Playlist> Head = Source.GetPlaylistHead(Id, Token);
    if (!Head) {
        return std::unexpected(Head.error());
    }
    Head->Id = Id;
    if (Head->ContinuationToken.empty()) {
        if (Head->TrackCount <= 0) {
            Head->TrackCount = static_cast<int>(Head->Tracks.size());
        }
        return Head;
    }
    // Unchanged: same count, same first entries, and (for an owned playlist) every old entry
    // has its playlist-entry id. A track added locally has none until the server lists it.
    const bool bSameHead = Old && Head->TrackCount > 0 && Old->TrackCount == Head->TrackCount && IsWhole(*Old) && Old->Tracks.size() >= Head->Tracks.size() &&
                           std::equal(Head->Tracks.begin(), Head->Tracks.end(), Old->Tracks.begin(), SameEntry);
    const bool bEntryIds = Old && (!Head->bOwned || std::ranges::none_of(Old->Tracks, [](const Track& T) { return T.SetVideoId.empty(); }));
    if (bSameHead && bEntryIds) {
        Head->Tracks = Old->Tracks;
        Head->ContinuationToken.clear();
        return Head;
    }
    ++Requests;
    Result<Playlist> Full = Source.GetPlaylist(Id, Token);
    if (Full) {
        Full->Id = Id;
        if (Full->TrackCount <= 0) {
            Full->TrackCount = static_cast<int>(Full->Tracks.size());
        }
    }
    return Full;
}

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
    int Requests = 0;

    Report("liked songs", 0, 1);
    Result<Playlist> Liked = FetchLiked(Previous->FindPlaylist("LM"), Token, Requests);
    if (!Liked) {
        return std::unexpected(Liked.error());
    }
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
        std::string Id = BareId(C.BrowseId);
        if (Id.empty() || Id == "LM" || Id == "SE") {
            continue; // liked songs already done; "SE" = episodes for later (podcasts, out of scope)
        }
        // Incremental: reuse the previous copy when title and count are unchanged.
        const Playlist* Old = Previous->FindPlaylist(Id);
        const int ListedCount = ListedTrackCount(C.Subtitle);
        // The old copy must also be whole: copies synced before 2026-11-26 stopped at 100 tracks
        // (the continuation token had moved) while carrying the listed count. A few missing
        // tracks (unavailable ones YTM counts but doesn't list) are tolerated.
        if (Old && Old->Title == C.Title && ListedCount > 0 && Old->TrackCount == ListedCount && IsWhole(*Old)) {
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

Result<RefreshOutcome> SyncService::RefreshTarget(const LibraryTarget& Target, const std::stop_token& Token) {
    const std::uint64_t StartEpoch = Cache.GetEpoch(); // a switch mid-refresh fails the publish
    const std::shared_ptr<const LibrarySnapshot> Before = Cache.GetLibrary();
    RefreshOutcome Out;
    Result<bool> Published = false;
    switch (Target.Section) {
        case LibrarySection::Liked: {
            Result<Playlist> Liked = FetchLiked(Before->FindPlaylist("LM"), Token, Out.Requests);
            if (!Liked) {
                return std::unexpected(Liked.error());
            }
            Published = Cache.Update([&Liked](LibrarySnapshot& S) {
                Upsert(S, std::move(*Liked));
                return true;
            }, StartEpoch);
            break;
        }
        case LibrarySection::Playlist: {
            const std::string Id = BareId(Target.PlaylistId);
            if (Id.empty()) {
                return MakeError(ErrorCode::InvalidArgument, "no playlist to refresh");
            }
            Result<Playlist> Fresh = FetchPlaylist(Id, Before->FindPlaylist(Id), Token, Out.Requests);
            if (!Fresh && Fresh.error().Code == ErrorCode::NotFound) {
                // Deleted (here or elsewhere): the local copy goes too.
                Published = Cache.Update([&Id](LibrarySnapshot& S) { return std::erase_if(S.Playlists, [&Id](const Playlist& P) { return P.Id == Id; }) > 0; },
                                         StartEpoch);
                break;
            }
            if (!Fresh) {
                return std::unexpected(Fresh.error());
            }
            Published = Cache.Update([&Fresh, &Id](LibrarySnapshot& S) {
                if (!S.FindPlaylist(Id) && !Fresh->bOwned) {
                    return false; // edited but not in the library (someone else's): don't add it
                }
                Upsert(S, std::move(*Fresh));
                return true;
            }, StartEpoch);
            break;
        }
        case LibrarySection::PlaylistList: {
            ++Out.Requests;
            Result<std::vector<Card>> Cards = Source.GetLibraryPlaylists(Token);
            if (!Cards) {
                return std::unexpected(Cards.error());
            }
            std::vector<LibraryTarget> FollowUps;
            Published = Cache.Update([&Cards, &FollowUps](LibrarySnapshot& S) {
                std::vector<Playlist> Next;
                if (const Playlist* Liked = S.FindPlaylist("LM")) {
                    Next.push_back(*Liked);
                }
                for (const Card& C : *Cards) {
                    const std::string Id = BareId(C.BrowseId);
                    if (Id.empty() || Id == "LM" || Id == "SE" || std::ranges::any_of(Next, [&Id](const Playlist& P) { return P.Id == Id; })) {
                        continue;
                    }
                    const int Listed = ListedTrackCount(C.Subtitle);
                    if (const Playlist* Old = S.FindPlaylist(Id)) {
                        Playlist Kept = *Old;
                        if (!C.Title.empty()) {
                            Kept.Title = C.Title;
                        }
                        if (Listed > 0 && Listed != Kept.TrackCount) {
                            FollowUps.push_back({LibrarySection::Playlist, Id}); // its tracks changed too
                        }
                        Next.push_back(std::move(Kept));
                        continue;
                    }
                    Next.push_back(Playlist{.Id = Id, .Title = C.Title, .TrackCount = Listed, .ThumbnailUrl = C.ThumbnailUrl});
                    FollowUps.push_back({LibrarySection::Playlist, Id}); // new here: fetch its tracks
                }
                S.Playlists = std::move(Next);
                return true;
            }, StartEpoch);
            Out.FollowUps = std::move(FollowUps);
            break;
        }
        case LibrarySection::Albums:
        case LibrarySection::Subscriptions: {
            const bool bAlbums = Target.Section == LibrarySection::Albums;
            ++Out.Requests;
            Result<std::vector<Card>> Cards = bAlbums ? Source.GetLibraryAlbums(Token) : Source.GetLibrarySubscriptions(Token);
            if (!Cards) {
                return std::unexpected(Cards.error());
            }
            Published = Cache.Update([&Cards, bAlbums](LibrarySnapshot& S) {
                (bAlbums ? S.Albums : S.Subscriptions) = std::move(*Cards);
                return true;
            }, StartEpoch);
            break;
        }
    }
    if (!Published) {
        return std::unexpected(Published.error());
    }
    Out.bChanged = *Published;
    return Out;
}

} // namespace unsignedhx
