#include "engine/Public/Migration/MigrationService.h"

#include <algorithm>
#include <condition_variable>
#include <format>
#include <fstream>
#include <map>
#include <set>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Migration/OAuthLoopback.h"
#include "engine/Public/Migration/Pkce.h"
#include "engine/Public/Migration/SpotifyExport.h"
#include "engine/Public/Migration/TrackMatcher.h"

namespace unsignedhx {

namespace {
    /** Appended to the description of every playlist the migration creates (and how a lost job finds it again). */
    constexpr const char* PlaylistMarker = "Imported from Spotify by Unrecorded";
    constexpr const char* KeyId = "spotify";
    constexpr std::size_t PendingDisplayCap = 500;
    constexpr std::size_t SnapshotsKept = 10;

    std::int64_t NowUnix() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }
    std::int64_t NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

    Result<nlohmann::json> ReadJsonFile(const std::filesystem::path& File, const std::uintmax_t MaxBytes) {
        std::error_code Ec;
        const std::uintmax_t Size = std::filesystem::file_size(File, Ec);
        if (Ec || Size == 0) {
            return MakeError(ErrorCode::NotFound, "no file");
        }
        if (Size > MaxBytes) {
            return MakeError(ErrorCode::InvalidArgument, "file too large");
        }
        std::ifstream In(File, std::ios::binary);
        const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        return ParseJson(Text, JsonLimits{.MaxDepth = 24, .MaxBytes = MaxBytes});
    }

    Result<void> WriteJsonFile(const std::filesystem::path& File, const nlohmann::json& Doc) {
        std::error_code Ec;
        std::filesystem::create_directories(File.parent_path(), Ec);
        const std::string Text = Doc.dump();
        return WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    }

    std::string Str(const nlohmann::json& J, const char* Name, const std::size_t Max = 300) {
        if (!J.is_object()) {
            return {};
        }
        const auto It = J.find(Name);
        return It != J.end() && It->is_string() ? CleanText(It->get<std::string>(), Max) : std::string();
    }

    std::string JoinArtists(const std::vector<ArtistRef>& Artists) {
        std::string Out;
        for (const ArtistRef& A : Artists) {
            Out += (Out.empty() ? "" : ", ") + A.Name;
        }
        return Out;
    }

    bool IsTransient(const ErrorCode Code) {
        return Code == ErrorCode::RateLimited || Code == ErrorCode::NetworkUnavailable || Code == ErrorCode::Timeout || Code == ErrorCode::HttpError ||
               Code == ErrorCode::BotCheck;
    }

    bool NeedsUser(const ErrorCode Code) { return Code == ErrorCode::NotSignedIn || Code == ErrorCode::AuthExpired; }

    /** How well a search card names the album or artist we want (0..1). */
    double EntityScore(const std::string& WantName, const std::vector<std::string>& WantArtists, const Card& C) {
        const std::string A = TrackMatcher::NormaliseTitle(WantName);
        const std::string B = TrackMatcher::NormaliseTitle(C.Title);
        double Title = A == B ? 1.0 : (!A.empty() && !B.empty() && (A.find(B) != std::string::npos || B.find(A) != std::string::npos)) ? 0.7 : 0.0;
        if (WantArtists.empty()) {
            return Title;
        }
        std::vector<std::string> Have;
        for (const ArtistRef& R : C.Artists) {
            Have.push_back(TrackMatcher::NormaliseArtist(R.Name));
        }
        const std::string Subtitle = TrackMatcher::NormaliseArtist(C.Subtitle);
        const std::string Want = TrackMatcher::NormaliseArtist(WantArtists.front());
        const bool bArtist = std::ranges::any_of(Have, [&](const std::string& H) { return H == Want; }) || (!Want.empty() && Subtitle.find(Want) != std::string::npos);
        return 0.6 * Title + (bArtist ? 0.4 : 0.0);
    }

    struct PairState {
        std::string Id;
        std::string Name;
        bool bLiked = false;
        std::string SpotifyPlaylistId;
        std::string YtmPlaylistId;
        std::vector<SyncLink> Baseline;
        std::vector<SyncLink> PreviousBaseline;
        std::string Status = "idle";
        std::string StatusText;
        std::int64_t LastSyncAt = 0;
        std::string SpotifySnapshot;
        int SpotifyTotal = -1;
        std::vector<std::string> SpotifyHead;
        std::vector<SyncItem> SpotifyItems;
        std::optional<SyncPlan> Pending;
        bool bPendingIsPreview = false;
        std::vector<SyncChange> LastApplied;
        int Unmatched = 0;
        bool bEnabled = true;
    };

    nlohmann::json ItemsJson(const std::vector<SyncItem>& Items) {
        nlohmann::json Out = nlohmann::json::array();
        for (const SyncItem& I : Items) {
            Out.push_back({I.Id, I.Title, I.Artists, I.SetVideoId});
        }
        return Out;
    }

    std::vector<SyncItem> ItemsFrom(const nlohmann::json& J, const bool bVideoIds) {
        std::vector<SyncItem> Out;
        if (!J.is_array()) {
            return Out;
        }
        for (const nlohmann::json& Row : J) {
            if (!Row.is_array() || Row.size() < 3 || !Row[0].is_string() || Out.size() >= 50'000) {
                continue;
            }
            SyncItem I;
            I.Id = Row[0].get<std::string>();
            if (!(bVideoIds ? IsValidVideoId(I.Id) : IsValidSpotifyId(I.Id))) {
                continue;
            }
            I.Title = Row[1].is_string() ? CleanText(Row[1].get<std::string>()) : std::string();
            I.Artists = Row[2].is_string() ? CleanText(Row[2].get<std::string>()) : std::string();
            if (Row.size() > 3 && Row[3].is_string()) {
                I.SetVideoId = CleanText(Row[3].get<std::string>(), 64);
            }
            Out.push_back(std::move(I));
        }
        return Out;
    }

    nlohmann::json LinksJson(const std::vector<SyncLink>& Links) {
        nlohmann::json Out = nlohmann::json::array();
        for (const SyncLink& L : Links) {
            Out.push_back({L.SpotifyId, L.VideoId});
        }
        return Out;
    }

    std::vector<SyncLink> LinksFrom(const nlohmann::json& J) {
        std::vector<SyncLink> Out;
        if (!J.is_array()) {
            return Out;
        }
        for (const nlohmann::json& Row : J) {
            if (Row.is_array() && Row.size() == 2 && Row[0].is_string() && Row[1].is_string() && IsValidSpotifyId(Row[0].get<std::string>()) &&
                IsValidVideoId(Row[1].get<std::string>()) && Out.size() < 50'000) {
                Out.push_back({Row[0].get<std::string>(), Row[1].get<std::string>()});
            }
        }
        return Out;
    }

    nlohmann::json PlanJson(const SyncPlan& Plan) {
        nlohmann::json Changes = nlohmann::json::array();
        for (const SyncChange& C : Plan.Changes) {
            Changes.push_back(SyncPlanner::ToJson(C));
        }
        return {{"changes", std::move(Changes)}, {"new_baseline", LinksJson(Plan.NewBaseline)}, {"notes", Plan.Notes},
                {"unmatched", Plan.UnmatchedFromSpotify.size() + Plan.UnmatchedFromYtm.size()}};
    }

    std::optional<SyncPlan> PlanFrom(const nlohmann::json& J) {
        if (!J.is_object()) {
            return std::nullopt;
        }
        SyncPlan Plan;
        if (const auto It = J.find("changes"); It != J.end() && It->is_array()) {
            for (const nlohmann::json& C : *It) {
                if (std::optional<SyncChange> Read = SyncPlanner::ChangeFromJson(C)) {
                    Plan.Changes.push_back(std::move(*Read));
                }
            }
        }
        if (const auto It = J.find("new_baseline"); It != J.end()) {
            Plan.NewBaseline = LinksFrom(*It);
        }
        if (const auto It = J.find("notes"); It != J.end() && It->is_array()) {
            for (const nlohmann::json& N : *It) {
                if (N.is_string() && Plan.Notes.size() < 200) {
                    Plan.Notes.push_back(CleanText(N.get<std::string>()));
                }
            }
        }
        return Plan;
    }

    nlohmann::json PairJson(const PairState& P) {
        nlohmann::json Applied = nlohmann::json::array();
        for (const SyncChange& C : P.LastApplied) {
            Applied.push_back(SyncPlanner::ToJson(C));
        }
        nlohmann::json J = {{"id", P.Id},
                            {"name", P.Name},
                            {"liked", P.bLiked},
                            {"spotify_playlist_id", P.SpotifyPlaylistId},
                            {"ytm_playlist_id", P.YtmPlaylistId},
                            {"baseline", LinksJson(P.Baseline)},
                            {"previous_baseline", LinksJson(P.PreviousBaseline)},
                            {"status", P.Status},
                            {"status_text", P.StatusText},
                            {"last_sync", P.LastSyncAt},
                            {"spotify_snapshot", P.SpotifySnapshot},
                            {"spotify_total", P.SpotifyTotal},
                            {"spotify_head", P.SpotifyHead},
                            {"spotify_items", ItemsJson(P.SpotifyItems)},
                            {"last_applied", std::move(Applied)},
                            {"unmatched", P.Unmatched},
                            {"enabled", P.bEnabled}};
        if (P.Pending) {
            J["pending"] = PlanJson(*P.Pending);
            J["pending_is_preview"] = P.bPendingIsPreview;
        }
        return J;
    }

    PairState PairFrom(const nlohmann::json& J) {
        PairState P;
        P.Id = Str(J, "id", 16);
        P.Name = Str(J, "name", 200);
        P.bLiked = J.contains("liked") && J["liked"].is_boolean() && J["liked"].get<bool>();
        P.SpotifyPlaylistId = Str(J, "spotify_playlist_id", 22);
        P.YtmPlaylistId = Str(J, "ytm_playlist_id", 64);
        if (const auto It = J.find("baseline"); It != J.end()) {
            P.Baseline = LinksFrom(*It);
        }
        if (const auto It = J.find("previous_baseline"); It != J.end()) {
            P.PreviousBaseline = LinksFrom(*It);
        }
        P.Status = Str(J, "status", 24);
        if (P.Status.empty()) {
            P.Status = "idle";
        }
        P.StatusText = Str(J, "status_text");
        if (const auto It = J.find("last_sync"); It != J.end() && It->is_number_integer()) {
            P.LastSyncAt = It->get<std::int64_t>();
        }
        P.SpotifySnapshot = Str(J, "spotify_snapshot", 128);
        if (const auto It = J.find("spotify_total"); It != J.end() && It->is_number_integer()) {
            P.SpotifyTotal = static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), -1, 1'000'000));
        }
        if (const auto It = J.find("spotify_head"); It != J.end() && It->is_array()) {
            for (const nlohmann::json& Id : *It) {
                if (Id.is_string() && IsValidSpotifyId(Id.get<std::string>()) && P.SpotifyHead.size() < 50) {
                    P.SpotifyHead.push_back(Id.get<std::string>());
                }
            }
        }
        if (const auto It = J.find("spotify_items"); It != J.end()) {
            P.SpotifyItems = ItemsFrom(*It, false);
        }
        if (const auto It = J.find("last_applied"); It != J.end() && It->is_array()) {
            for (const nlohmann::json& C : *It) {
                if (std::optional<SyncChange> Read = SyncPlanner::ChangeFromJson(C)) {
                    P.LastApplied.push_back(std::move(*Read));
                }
            }
        }
        if (const auto It = J.find("pending"); It != J.end()) {
            P.Pending = PlanFrom(*It);
            P.bPendingIsPreview = J.contains("pending_is_preview") && J["pending_is_preview"].is_boolean() && J["pending_is_preview"].get<bool>();
        }
        if (const auto It = J.find("unmatched"); It != J.end() && It->is_number_integer()) {
            P.Unmatched = static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), 0, 1'000'000));
        }
        P.bEnabled = !J.contains("enabled") || !J["enabled"].is_boolean() || J["enabled"].get<bool>();
        return P;
    }

    SyncPairView ViewOf(const PairState& P) {
        SyncPairView V;
        V.Id = P.Id;
        V.Name = P.Name;
        V.bLikedSongs = P.bLiked;
        V.Status = P.Status;
        V.StatusText = P.StatusText;
        V.LastSyncAtUnix = P.LastSyncAt;
        V.Linked = static_cast<int>(P.Baseline.size());
        V.Unmatched = P.Unmatched;
        V.bCanUndo = !P.LastApplied.empty();
        if (P.Pending) {
            V.PendingAdds = P.Pending->Additions();
            V.PendingRemoves = P.Pending->Removals();
            V.Pending.assign(P.Pending->Changes.begin(), P.Pending->Changes.begin() + static_cast<std::ptrdiff_t>(std::min(P.Pending->Changes.size(), PendingDisplayCap)));
        }
        return V;
    }
} // namespace

struct MigrationService::Impl {
    MigrationServiceOptions Options;
    IYtmTarget& Ytm;
    SpotifyClient Spotify;
    ApiKeyStore Keys;
    RateLimiter Pace;

    mutable std::mutex Mutex;
    // --- Guarded by Mutex ---
    MatchCache Matches;
    std::optional<MigrationJob> Job;
    SourceLibrary Source;
    bool bLoadingSource = false;
    std::string SourceProgress;
    bool bRunning = false;
    std::string CurrentItem;
    std::string SpotifyName;
    std::string SpotifyUserId;
    std::string SpotifyClientId;
    bool bConnecting = false;
    bool bSyncEnabled = false;
    bool bSyncBusy = false;
    int PollMinutes = 15;
    std::int64_t LastPollUnix = 0;
    std::string SyncAccountKey;
    /** The Spotify user the sync was set up with: a sync never runs against another Spotify account. */
    std::string SyncSpotifyUserId;
    std::vector<PairState> Pairs;
    std::optional<SyncStartMode> SetupMode;
    std::vector<PairState> SetupPairs;
    bool bPollQueued = false;
    std::stop_source RunStop;
    std::stop_source ConnectStop;

    std::jthread ConnectThread;
    std::jthread Ticker;
    /** Last: joined first. */
    TaskPool Worker{1};

    explicit Impl(MigrationServiceOptions InOptions)
        : Options(std::move(InOptions)), Ytm(*Options.Ytm), Spotify(Options.SpotifySend, Options.Endpoints), Keys(Options.Directory, Options.KeyProtection),
          Pace(Options.PaceCapacity, Options.PaceRefillPerSecond, Options.PaceJitter), Matches(Options.Directory / "matches.json") {}

    std::filesystem::path FileOf(const char* Name) const { return Options.Directory / Name; }

    // --- Persistence (caller holds Mutex) ---
    void SaveJobLocked() {
        if (!Job) {
            std::error_code Ec;
            std::filesystem::remove(FileOf("job.json"), Ec);
            return;
        }
        if (Result<void> R = WriteJsonFile(FileOf("job.json"), Job->ToJson()); !R) {
            YTM_LOG(LogMigration, Warning, "job.json not saved: {}", R.error().ToString());
        }
        (void)Matches.Save();
    }

    void SaveSyncLocked() {
        nlohmann::json PairsJson = nlohmann::json::array();
        for (const PairState& P : Pairs) {
            PairsJson.push_back(PairJson(P));
        }
        const nlohmann::json Doc = {{"version", 1},
                                    {"enabled", bSyncEnabled},
                                    {"poll_minutes", PollMinutes},
                                    {"account_key", SyncAccountKey},
                                    {"spotify_user_id", SyncSpotifyUserId},
                                    {"last_poll", LastPollUnix},
                                    {"pairs", std::move(PairsJson)}};
        if (Result<void> R = WriteJsonFile(FileOf("sync.json"), Doc); !R) {
            YTM_LOG(LogMigration, Warning, "sync.json not saved: {}", R.error().ToString());
        }
        (void)Matches.Save();
    }

    void SaveSpotifyLocked() {
        const nlohmann::json Doc = {{"version", 1}, {"client_id", SpotifyClientId}, {"user_id", SpotifyUserId}, {"name", SpotifyName}};
        (void)WriteJsonFile(FileOf("spotify.json"), Doc);
    }

    void LoadAll() {
        std::scoped_lock Lock(Mutex);
        Matches.Load();
        if (Result<nlohmann::json> S = ReadJsonFile(FileOf("spotify.json"), 64 * 1024); S && S->is_object()) {
            SpotifyClientId = Str(*S, "client_id", 32);
            SpotifyUserId = Str(*S, "user_id", 128);
            SpotifyName = Str(*S, "name", 120);
            if (!SpotifyClient::IsValidClientId(SpotifyClientId)) {
                SpotifyClientId.clear();
            }
        }
        if (!SpotifyClientId.empty() && Keys.HasKey(KeyId)) {
            if (Result<std::string> Refresh = Keys.Load(KeyId); Refresh) {
                Spotify.SetCredentials(SpotifyClientId, *Refresh);
                ApiKeyStore::WipeSecret(*Refresh);
            } else {
                YTM_LOG(LogMigration, Warning, "the stored Spotify sign-in can't be opened; connect Spotify again");
            }
        }
        if (Result<nlohmann::json> J = ReadJsonFile(FileOf("job.json"), 128ull * 1024 * 1024); J) {
            if (Result<MigrationJob> Read = MigrationJob::FromJson(*J); Read) {
                Job = std::move(*Read);
                if (Job->Phase == MigrationPhase::Matching || Job->Phase == MigrationPhase::Writing) {
                    Job->bPaused = true; // comes back paused after a restart; the user resumes
                }
            } else {
                YTM_LOG(LogMigration, Warning, "job.json is unreadable and was ignored");
            }
        }
        if (Result<nlohmann::json> J = ReadJsonFile(FileOf("sync.json"), 128ull * 1024 * 1024); J && J->is_object()) {
            bSyncEnabled = J->contains("enabled") && (*J)["enabled"].is_boolean() && (*J)["enabled"].get<bool>();
            if (const auto It = J->find("poll_minutes"); It != J->end() && It->is_number_integer()) {
                PollMinutes = static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), 5, 1440));
            }
            if (const auto It = J->find("last_poll"); It != J->end() && It->is_number_integer()) {
                LastPollUnix = It->get<std::int64_t>();
            }
            SyncAccountKey = Str(*J, "account_key", 64);
            SyncSpotifyUserId = Str(*J, "spotify_user_id", 128);
            if (const auto It = J->find("pairs"); It != J->end() && It->is_array()) {
                for (const nlohmann::json& P : *It) {
                    PairState Read = PairFrom(P);
                    if (!Read.Id.empty() && Pairs.size() < 50) {
                        Pairs.push_back(std::move(Read));
                    }
                }
            }
        }
    }

    MigrationSnapshot SnapshotLocked() const {
        MigrationSnapshot S;
        S.bSpotifyConnected = Spotify.HasCredentials();
        S.bConnecting = bConnecting;
        S.SpotifyName = SpotifyName;
        S.Source.Origin = Source.Origin;
        S.Source.Liked = static_cast<int>(Source.Liked.size());
        S.Source.Albums = static_cast<int>(Source.Albums.size());
        S.Source.Artists = static_cast<int>(Source.Artists.size());
        S.Source.Skipped = Source.SkippedRows;
        for (const SourcePlaylist& P : Source.Playlists) {
            S.Source.Playlists.push_back({P.Name, static_cast<int>(P.Tracks.size()), P.TotalItems, P.bItemsReadable, P.bOwned, P.Id});
        }
        S.bLoadingSource = bLoadingSource;
        S.SourceProgress = SourceProgress;
        if (Job) {
            S.Phase = Job->Phase;
            S.bPaused = Job->bPaused;
            S.Counts = Job->Count(Matches);
            S.LastError = Job->LastError;
            S.bAccountMismatch = !Job->AccountKey.empty() && Job->AccountKey != Ytm.AccountKey() && Job->Phase != MigrationPhase::Done &&
                                 Job->Phase != MigrationPhase::Cancelled;
        }
        S.bRunning = bRunning;
        S.CurrentItem = CurrentItem;
        S.bSyncEnabled = bSyncEnabled;
        S.bSyncBusy = bSyncBusy;
        S.PollMinutes = PollMinutes;
        S.LastPollUnix = LastPollUnix;
        for (const PairState& P : Pairs) {
            S.Pairs.push_back(ViewOf(P));
        }
        for (const PairState& P : SetupPairs) {
            S.SetupPairs.push_back(ViewOf(P));
        }
        S.bSetupPending = SetupMode.has_value();
        S.SetupMode = SetupMode.value_or(SyncStartMode::Merge);
        if (bSyncEnabled && !SyncAccountKey.empty() && SyncAccountKey != Ytm.AccountKey()) {
            S.bAccountMismatch = true;
        }
        return S;
    }

    void Publish() {
        MigrationSnapshot S;
        {
            std::scoped_lock Lock(Mutex);
            S = SnapshotLocked();
        }
        if (Options.OnChanged) {
            Options.OnChanged(S);
        }
    }

    /** Waits for the slow bucket; false when stopped. */
    bool Paced(const std::stop_token& Token) { return Pace.Acquire(Token); }

    void Sleep(const std::chrono::milliseconds Duration, const std::stop_token& Token) {
        std::mutex M;
        std::condition_variable_any Cv;
        std::unique_lock Lock(M);
        Cv.wait_for(Lock, Token, Duration, [] { return false; });
    }

    // --- Matching ---
    /** Searches YouTube Music for one song and classifies the results. */
    Result<MatchOutcome> MatchOne(const SourceTrack& Song, const std::stop_token& Token) {
        if (!Paced(Token)) {
            return MakeError(ErrorCode::Cancelled, "stopped");
        }
        Result<std::vector<Track>> Results = Ytm.SearchSongs(TrackMatcher::SearchQuery(Song), Token);
        if (!Results) {
            return std::unexpected(Results.error());
        }
        return TrackMatcher::Classify(Song, *Results);
    }

    /** Phases in which RunJob has work to do (Matching, Writing). */
    static bool IsRunnablePhase(const MigrationPhase Phase) {
        switch (Phase) {
            case MigrationPhase::Matching:
            case MigrationPhase::Writing:
                return true;
            case MigrationPhase::Idle:
            case MigrationPhase::Review:
            case MigrationPhase::Done:
            case MigrationPhase::Cancelled:
            case MigrationPhase::Failed:
                return false;
        }
        return false;
    }

    // --- The job runner (worker thread) ---
    void RunJob(const std::stop_token& PoolToken) {
        std::stop_source Local;
        {
            std::scoped_lock Lock(Mutex);
            // Only a job that still has work runs. A run queued behind other worker work can find
            // the job cancelled (or finished) by then; running it anyway turned "nothing to do"
            // into Done and saved a cancelled migration as finished (ADR-0235).
            if (!Job || Job->bPaused || bRunning || !IsRunnablePhase(Job->Phase)) {
                return;
            }
            if (Job->AccountKey != Ytm.AccountKey()) {
                Job->LastError = "This migration writes to another YouTube Music account. Switch back to it to continue, or start a new migration.";
                Job->bPaused = true;
                SaveJobLocked();
                return;
            }
            bRunning = true;
            RunStop = Local;
            Job->LastError.clear();
        }
        Publish();
        const std::stop_token Token = Local.get_token();
        std::stop_callback Chain(PoolToken, [&Local] { Local.request_stop(); });
        std::set<std::string> Liked;
        for (const Track& T : Ytm.LikedSongs()) {
            Liked.insert(T.VideoId);
        }
        // job.json and matches.json grow with the library: write them at most every 5 s (a lost
        // tail is harmless, a re-run dedupes against the library). Created playlists save at once.
        auto LastSave = std::chrono::steady_clock::now();
        int ConsecutiveErrors = 0;
        auto LastPublish = std::chrono::steady_clock::now();
        while (!Token.stop_requested()) {
            MigrationStep Step;
            SourceTrack Song;
            {
                std::scoped_lock Lock(Mutex);
                // Cancel() sets the phase and then stops this run; between the loop's stop check
                // and this lock the phase is the one to trust.
                if (!Job || Job->bPaused || Token.stop_requested() || !IsRunnablePhase(Job->Phase)) {
                    break;
                }
                if (Job->AccountKey != Ytm.AccountKey()) {
                    // The user switched accounts mid-run: never write another account's library.
                    Job->LastError = "You switched YouTube Music accounts, so the migration paused. Switch back to continue.";
                    Job->bPaused = true;
                    SaveJobLocked();
                    break;
                }
                Step = Job->Next(Matches);
                if (Step.What == MigrationStep::Kind::None && Job->Phase == MigrationPhase::Matching) {
                    Job->Phase = MigrationPhase::Writing;
                    SaveJobLocked();
                    continue;
                }
                if (!Step.Key.empty()) {
                    Song = Job->Tracks.at(Step.Key);
                    CurrentItem = Song.Title + (Song.Artists.empty() ? "" : " - " + Song.Artists.front());
                }
                if (Step.What == MigrationStep::Kind::EnterReview || Step.What == MigrationStep::Kind::Finish || Step.What == MigrationStep::Kind::None) {
                    Job->Phase = Step.What == MigrationStep::Kind::EnterReview ? MigrationPhase::Review : MigrationPhase::Done;
                    CurrentItem.clear();
                    SaveJobLocked();
                    YTM_LOG(LogMigration, Info, "Migration: {}", MigrationPhaseName(Job->Phase));
                    break;
                }
            }
            const Result<void> Outcome = RunStep(Step, Song, Liked, Token);
            if (Token.stop_requested()) {
                break;
            }
            if (!Outcome) {
                const ErrorCode Code = Outcome.error().Code;
                std::scoped_lock Lock(Mutex);
                if (NeedsUser(Code)) {
                    Job->LastError = Code == ErrorCode::NotSignedIn ? "Sign in to YouTube Music to continue the migration." : "Your YouTube Music sign-in expired. Sign in again to continue.";
                    Job->bPaused = true;
                    SaveJobLocked();
                    break;
                }
                if (IsTransient(Code)) {
                    if (++ConsecutiveErrors >= 5) {
                        Job->LastError = "YouTube Music kept refusing requests, so the migration paused. Resume it later.";
                        Job->bPaused = true;
                        SaveJobLocked();
                        break;
                    }
                    Job->LastError = "YouTube Music asked to slow down; waiting a minute.";
                } else {
                    // A permanent failure of this one item: don't retry it in this run.
                    if (!Step.Key.empty()) {
                        Job->FailedKeys.insert(Step.Key);
                    }
                    if (Step.What == MigrationStep::Kind::SaveAlbum && Step.Index < Job->Albums.size()) {
                        Job->Albums[Step.Index].State = JobItemState::Failed;
                    }
                    if (Step.What == MigrationStep::Kind::FollowArtist && Step.Index < Job->Artists.size()) {
                        Job->Artists[Step.Index].State = JobItemState::Failed;
                    }
                    if (Step.What == MigrationStep::Kind::FillPlaylist && Step.Index < Job->Playlists.size()) {
                        for (const std::string& Key : Job->Playlists[Step.Index].TrackKeys) {
                            if (!Job->Playlists[Step.Index].WrittenKeys.contains(Key)) {
                                Job->FailedKeys.insert(Key);
                            }
                        }
                    }
                    ConsecutiveErrors = 0;
                    continue;
                }
            } else {
                ConsecutiveErrors = 0;
            }
            if (!Outcome && IsTransient(Outcome.error().Code)) {
                Publish();
                Sleep(Options.ErrorBackoff, Token);
                continue;
            }
            if (std::chrono::steady_clock::now() - LastSave > std::chrono::seconds{5}) {
                std::scoped_lock Lock(Mutex);
                SaveJobLocked();
                LastSave = std::chrono::steady_clock::now();
            }
            if (std::chrono::steady_clock::now() - LastPublish > std::chrono::milliseconds{300}) {
                Publish();
                LastPublish = std::chrono::steady_clock::now();
            }
        }
        {
            std::scoped_lock Lock(Mutex);
            bRunning = false;
            CurrentItem.clear();
            SaveJobLocked();
        }
        Publish();
    }

    Result<void> RunStep(const MigrationStep& Step, const SourceTrack& Song, std::set<std::string>& Liked, const std::stop_token& Token) {
        using K = MigrationStep::Kind;
        switch (Step.What) {
            case K::None:
            case K::EnterReview:
            case K::Finish:
                return {};
            case K::MatchSong: {
                Result<MatchOutcome> M = MatchOne(Song, Token);
                if (!M) {
                    return std::unexpected(M.error());
                }
                std::scoped_lock Lock(Mutex);
                Matches.Put(Step.Key, *M);
                return {};
            }
            case K::LikeSong: {
                std::string VideoId;
                {
                    std::scoped_lock Lock(Mutex);
                    VideoId = MigrationJob::WritableVideoId(Matches, Step.Key);
                }
                if (!Liked.contains(VideoId)) {
                    if (!Paced(Token)) {
                        return MakeError(ErrorCode::Cancelled, "stopped");
                    }
                    if (Result<void> R = Ytm.SetLiked(VideoId, true, Token); !R) {
                        return R;
                    }
                    Liked.insert(VideoId);
                }
                std::scoped_lock Lock(Mutex);
                Job->LikedWritten.insert(Step.Key);
                return {};
            }
            case K::FillPlaylist:
                return FillPlaylist(Step.Index, Token);
            case K::SaveAlbum:
                return SaveAlbum(Step.Index, Token);
            case K::FollowArtist:
                return FollowArtist(Step.Index, Token);
        }
        return {};
    }

    Result<void> FillPlaylist(const std::size_t Index, const std::stop_token& Token) {
        JobPlaylist P;
        std::vector<std::pair<std::string, std::string>> Pending; // key, video id
        {
            std::scoped_lock Lock(Mutex);
            P = Job->Playlists.at(Index);
            for (const std::string& Key : P.TrackKeys) {
                if (P.WrittenKeys.contains(Key) || Job->FailedKeys.contains(Key)) {
                    continue;
                }
                if (std::string Vid = MigrationJob::WritableVideoId(Matches, Key); !Vid.empty()) {
                    Pending.emplace_back(Key, std::move(Vid));
                }
            }
            CurrentItem = P.Name;
        }
        if (Pending.empty()) {
            return {};
        }
        const std::string Description = (P.Description.empty() ? std::string() : P.Description + "\n") + PlaylistMarker;
        if (P.YtmPlaylistId.empty()) {
            // A re-run whose job file was lost finds the playlist it made before by title and marker.
            for (const Playlist& Own : Ytm.OwnedPlaylists()) {
                if (Own.Title == P.Name && Own.Description.find(PlaylistMarker) != std::string::npos) {
                    P.YtmPlaylistId = Own.Id;
                    break;
                }
            }
        }
        std::set<std::string> Present;
        if (!P.YtmPlaylistId.empty()) {
            if (!Paced(Token)) {
                return MakeError(ErrorCode::Cancelled, "stopped");
            }
            Result<Playlist> Current = Ytm.GetPlaylist(P.YtmPlaylistId, Token);
            if (!Current && Current.error().Code == ErrorCode::NotFound) {
                P.YtmPlaylistId.clear(); // the user deleted it: make a new one
                P.WrittenKeys.clear();
            } else if (!Current) {
                return std::unexpected(Current.error());
            } else {
                for (const Track& T : Current->Tracks) {
                    Present.insert(T.VideoId);
                }
            }
        }
        std::vector<std::string> Batch;
        std::vector<std::string> BatchKeys;
        std::vector<std::string> AlreadyKeys;
        std::set<std::string> InBatch;
        for (const auto& [Key, Vid] : Pending) {
            if (Present.contains(Vid) || InBatch.contains(Vid)) {
                AlreadyKeys.push_back(Key);
                continue;
            }
            if (Batch.size() >= 50) {
                break;
            }
            Batch.push_back(Vid);
            BatchKeys.push_back(Key);
            InBatch.insert(Vid);
        }
        if (P.YtmPlaylistId.empty()) {
            if (!Paced(Token)) {
                return MakeError(ErrorCode::Cancelled, "stopped");
            }
            Result<std::string> Created = Ytm.CreatePlaylist(P.Name, Description, Batch, Token);
            if (!Created) {
                return std::unexpected(Created.error());
            }
            P.YtmPlaylistId = *Created;
            YTM_LOG(LogMigration, Info, "Migration: created a playlist with {} songs", Batch.size());
        } else if (!Batch.empty()) {
            if (!Paced(Token)) {
                return MakeError(ErrorCode::Cancelled, "stopped");
            }
            if (Result<void> Added = Ytm.AddToPlaylist(P.YtmPlaylistId, Batch, Token); !Added) {
                // Keep the playlist id even when this batch failed, so a retry appends instead of re-creating.
                std::scoped_lock Lock(Mutex);
                Job->Playlists.at(Index).YtmPlaylistId = P.YtmPlaylistId;
                return Added;
            }
        }
        std::scoped_lock Lock(Mutex);
        JobPlaylist& Live = Job->Playlists.at(Index);
        if (Live.YtmPlaylistId != P.YtmPlaylistId) {
            Live.WrittenKeys = P.WrittenKeys;
        }
        Live.YtmPlaylistId = P.YtmPlaylistId;
        for (const std::string& Key : BatchKeys) {
            Live.WrittenKeys.insert(Key);
        }
        for (const std::string& Key : AlreadyKeys) {
            Live.WrittenKeys.insert(Key);
        }
        SaveJobLocked(); // a created playlist id must never be lost
        return {};
    }

    Result<void> SaveAlbum(const std::size_t Index, const std::stop_token& Token) {
        JobEntity E;
        {
            std::scoped_lock Lock(Mutex);
            E = Job->Albums.at(Index);
            CurrentItem = E.Name;
        }
        if (!Paced(Token)) {
            return MakeError(ErrorCode::Cancelled, "stopped");
        }
        Result<std::vector<Card>> Cards = Ytm.SearchAlbums(E.Name + (E.Artists.empty() ? "" : " " + E.Artists.front()), Token);
        if (!Cards) {
            return std::unexpected(Cards.error());
        }
        const Card* Best = nullptr;
        double BestScore = 0.0;
        for (const Card& C : *Cards) {
            if ((C.Kind == ItemKind::Album || C.Kind == ItemKind::Single) && !C.BrowseId.empty()) {
                if (const double S = EntityScore(E.Name, E.Artists, C); S > BestScore) {
                    BestScore = S;
                    Best = &C;
                }
            }
        }
        JobItemState State = JobItemState::NotFound;
        if (Best && BestScore >= 0.8) {
            if (!Paced(Token)) {
                return MakeError(ErrorCode::Cancelled, "stopped");
            }
            Result<Album> A = Ytm.GetAlbum(Best->BrowseId, Token);
            if (!A) {
                return std::unexpected(A.error());
            }
            if (A->bInLibrary) {
                State = JobItemState::AlreadyThere;
            } else if (!A->AudioPlaylistId.empty()) {
                if (!Paced(Token)) {
                    return MakeError(ErrorCode::Cancelled, "stopped");
                }
                if (Result<void> R = Ytm.SaveAlbum(A->AudioPlaylistId, A->BrowseId, Token); !R) {
                    return R;
                }
                State = JobItemState::Done;
            }
        }
        std::scoped_lock Lock(Mutex);
        Job->Albums.at(Index).State = State;
        return {};
    }

    Result<void> FollowArtist(const std::size_t Index, const std::stop_token& Token) {
        JobEntity E;
        {
            std::scoped_lock Lock(Mutex);
            E = Job->Artists.at(Index);
            CurrentItem = E.Name;
        }
        if (!Paced(Token)) {
            return MakeError(ErrorCode::Cancelled, "stopped");
        }
        Result<std::vector<Card>> Cards = Ytm.SearchArtists(E.Name, Token);
        if (!Cards) {
            return std::unexpected(Cards.error());
        }
        const std::string Want = TrackMatcher::NormaliseArtist(E.Name);
        const Card* Best = nullptr;
        for (const Card& C : *Cards) {
            if (C.Kind == ItemKind::Artist && !C.BrowseId.empty() && TrackMatcher::NormaliseArtist(C.Title) == Want) {
                Best = &C;
                break;
            }
        }
        JobItemState State = JobItemState::NotFound;
        if (Best) {
            if (!Paced(Token)) {
                return MakeError(ErrorCode::Cancelled, "stopped");
            }
            Result<Artist> A = Ytm.GetArtist(Best->BrowseId, Token);
            if (!A) {
                return std::unexpected(A.error());
            }
            if (A->bSubscribed) {
                State = JobItemState::AlreadyThere;
            } else {
                if (!Paced(Token)) {
                    return MakeError(ErrorCode::Cancelled, "stopped");
                }
                if (Result<void> R = Ytm.Subscribe(A->ChannelId.empty() ? Best->BrowseId : A->ChannelId, A->SubscribeParams, Token); !R) {
                    return R;
                }
                State = JobItemState::Done;
            }
        }
        std::scoped_lock Lock(Mutex);
        Job->Artists.at(Index).State = State;
        return {};
    }

    /** The setup mode under the lock. */
    std::optional<SyncStartMode> SetupModeCopy() {
        std::scoped_lock Lock(Mutex);
        return SetupMode;
    }

    /**
     * Why the sync must not write now (empty: it may). The baseline belongs to one YouTube Music
     * account and one Spotify user; against any other, every linked song would read as removed.
     * Caller holds Mutex.
     */
    std::string AccountProblemLocked() const {
        if (!SyncAccountKey.empty() && SyncAccountKey != Ytm.AccountKey()) {
            return "This sync belongs to another YouTube Music account. Switch back to it to sync.";
        }
        if (!SyncSpotifyUserId.empty() && SyncSpotifyUserId != SpotifyUserId) {
            return "This sync belongs to another Spotify account. Connect that Spotify account again, or remove the pairs and set the sync up anew.";
        }
        return {};
    }

    /** AccountProblemLocked under the lock. */
    std::string AccountProblem() const {
        std::scoped_lock Lock(Mutex);
        return AccountProblemLocked();
    }

    void QueueJob() {
        Worker.Submit([this](std::stop_token T) { RunJob(T); });
    }

    // --- Sync (worker thread) ---
    struct SideRead {
        std::vector<SyncItem> Spotify;
        std::vector<SyncItem> Ytm;
        std::map<std::string, SourceTrack> SpotifyTracks;
        std::map<std::string, Track> YtmTracks;
    };

    Result<SideRead> ReadSides(PairState& P, const bool bForceSpotify, const std::stop_token& Token) {
        SideRead Out;
        // --- Spotify ---
        bool bReuse = false;
        if (P.bLiked) {
            Result<SpotifyLikedHead> Head = Spotify.GetSavedTracksHead(Token);
            if (!Head) {
                return std::unexpected(Head.error());
            }
            bReuse = !bForceSpotify && Head->Total == P.SpotifyTotal && Head->NewestIds == P.SpotifyHead && !P.SpotifyItems.empty();
            if (!bReuse) {
                bool bComplete = true;
                Result<std::vector<SourceTrack>> All = Spotify.GetSavedTracks(Token, {}, &bComplete);
                if (!All) {
                    return std::unexpected(All.error());
                }
                if (!bComplete) {
                    // A partial read would make every unread song look removed on Spotify.
                    return MakeError(ErrorCode::InvalidState, "Spotify's Liked Songs couldn't be read completely, so nothing was changed. It tries again at the next sync.");
                }
                P.SpotifyItems.clear();
                for (const SourceTrack& T : *All) {
                    P.SpotifyItems.push_back({T.Id, T.Title, T.ArtistsText(), {}});
                    Out.SpotifyTracks[T.Id] = T;
                }
                P.SpotifyTotal = Head->Total;
                P.SpotifyHead = Head->NewestIds;
            }
        } else {
            std::string SelfId;
            {
                std::scoped_lock Lock(Mutex);
                SelfId = SpotifyUserId;
            }
            Result<SourcePlaylist> Header = Spotify.GetPlaylistHeader(P.SpotifyPlaylistId, SelfId, Token);
            if (!Header) {
                return std::unexpected(Header.error());
            }
            bReuse = !bForceSpotify && !Header->SnapshotId.empty() && Header->SnapshotId == P.SpotifySnapshot && !P.SpotifyItems.empty();
            if (!bReuse) {
                SourcePlaylist Full = *Header;
                if (Result<void> R = Spotify.GetPlaylistItems(Full, Token); !R) {
                    return std::unexpected(R.error());
                }
                if (!Full.bItemsReadable) {
                    return MakeError(ErrorCode::Forbidden, "Spotify doesn't let this app read that playlist (only your own playlists can be synced)");
                }
                if (!Full.bItemsComplete) {
                    return MakeError(ErrorCode::InvalidState, "That Spotify playlist couldn't be read completely, so nothing was changed. It tries again at the next sync.");
                }
                P.SpotifyItems.clear();
                std::set<std::string> Seen;
                for (const SourceTrack& T : Full.Tracks) {
                    if (Seen.insert(T.Id).second) {
                        P.SpotifyItems.push_back({T.Id, T.Title, T.ArtistsText(), {}});
                        Out.SpotifyTracks[T.Id] = T;
                    }
                }
                P.SpotifySnapshot = Header->SnapshotId;
            }
        }
        Out.Spotify = P.SpotifyItems;
        // --- YouTube Music: the synced library, refreshed first (coalesced, incremental) ---
        if (!Paced(Token)) {
            return MakeError(ErrorCode::Cancelled, "stopped");
        }
        if (Result<void> R = Ytm.RefreshLibrary(Token); !R && (NeedsUser(R.error().Code) || R.error().Code == ErrorCode::Cancelled)) {
            // Cancelled: stop here rather than compare against a library the refresh never finished.
            return std::unexpected(R.error());
        }
        std::vector<Track> Songs;
        if (P.bLiked) {
            if (!Ytm.LikedSongsComplete()) {
                // The library read stopped part-way (a continuation failed): the unread songs would look removed.
                return MakeError(ErrorCode::InvalidState, "YouTube Music's liked songs aren't fully synced yet, so nothing was changed. It tries again at the next sync.");
            }
            Songs = Ytm.LikedSongs();
        } else {
            bool bFound = false;
            for (const Playlist& Own : Ytm.OwnedPlaylists()) {
                if (Own.Id == P.YtmPlaylistId && IsWholePlaylist(Own)) {
                    Songs = Own.Tracks;
                    bFound = true;
                    break;
                }
            }
            if (!bFound) {
                if (!Paced(Token)) {
                    return MakeError(ErrorCode::Cancelled, "stopped");
                }
                Result<Playlist> Fresh = Ytm.GetPlaylist(P.YtmPlaylistId, Token);
                if (!Fresh) {
                    return std::unexpected(Fresh.error());
                }
                if (!IsWholePlaylist(*Fresh)) {
                    return MakeError(ErrorCode::InvalidState, "That YouTube Music playlist couldn't be read completely, so nothing was changed. It tries again at the next sync.");
                }
                Songs = Fresh->Tracks;
            }
        }
        std::set<std::string> Seen;
        for (const Track& T : Songs) {
            if (IsValidVideoId(T.VideoId) && Seen.insert(T.VideoId).second) {
                Out.Ytm.push_back({T.VideoId, T.Title, JoinArtists(T.Artists), T.SetVideoId});
                Out.YtmTracks[T.VideoId] = T;
            }
        }
        return Out;
    }

    /** Spotify item -> video id: the match cache, else one paced search (remembered either way). */
    std::optional<std::string> MapToYtm(const SyncItem& Item, const SideRead& Read, const std::stop_token& Token) {
        const std::string Key = "sp:" + Item.Id;
        {
            std::scoped_lock Lock(Mutex);
            if (const std::optional<MatchOutcome> M = Matches.Get(Key)) {
                if (M->bSkipped) {
                    return std::nullopt;
                }
                if ((M->Confidence == MatchConfidence::Matched || M->bUserChosen) && !M->VideoId.empty()) {
                    return M->VideoId;
                }
                if (M->Confidence != MatchConfidence::Pending) {
                    return std::nullopt; // searched before, nothing confident: the review list has it
                }
            }
        }
        SourceTrack Song;
        if (const auto It = Read.SpotifyTracks.find(Item.Id); It != Read.SpotifyTracks.end()) {
            Song = It->second;
        } else {
            Song.Id = Item.Id;
            Song.Title = Item.Title;
            Song.Artists = TrackMatcher::SplitArtists(Item.Artists);
        }
        Result<MatchOutcome> M = MatchOne(Song, Token);
        if (!M) {
            return std::nullopt;
        }
        std::scoped_lock Lock(Mutex);
        Matches.Put(Key, *M);
        if (M->Confidence == MatchConfidence::Matched) {
            Matches.PutSpotifyFor(M->VideoId, Item.Id);
            return M->VideoId;
        }
        return std::nullopt;
    }

    /** Video id -> Spotify track id: the reverse cache, else one Spotify search. */
    std::optional<std::string> MapToSpotify(const SyncItem& Item, const SideRead& Read, const std::stop_token& Token) {
        {
            std::scoped_lock Lock(Mutex);
            if (const std::optional<std::string> Known = Matches.GetSpotifyFor(Item.Id)) {
                return Known->empty() ? std::nullopt : Known;
            }
        }
        Track Song;
        if (const auto It = Read.YtmTracks.find(Item.Id); It != Read.YtmTracks.end()) {
            Song = It->second;
        } else {
            Song.VideoId = Item.Id;
            Song.Title = Item.Title;
            for (const std::string& Name : TrackMatcher::SplitArtists(Item.Artists)) {
                Song.Artists.push_back({{}, Name});
            }
        }
        const SourceTrack AsSource = TrackMatcher::FromYtm(Song);
        Result<std::vector<SourceTrack>> Found = Spotify.SearchTracks(TrackMatcher::SearchQuery(AsSource), Token);
        if (!Found) {
            return std::nullopt;
        }
        // Score Spotify results as "candidates" for the YouTube Music song (same matcher, reversed).
        std::vector<Track> Candidates;
        std::map<std::string, std::string> FakeIdToSpotify;
        int N = 0;
        for (const SourceTrack& T : *Found) {
            Track C;
            C.VideoId = std::format("sp{:09d}", N++); // a placeholder 11-character id for Classify
            C.Title = T.Title;
            for (const std::string& A : T.Artists) {
                C.Artists.push_back({{}, A});
            }
            C.Album.Name = T.Album;
            C.DurationSeconds = T.DurationMs / 1000;
            C.bExplicit = T.bExplicit;
            FakeIdToSpotify[C.VideoId] = T.Id;
            Candidates.push_back(std::move(C));
        }
        const MatchOutcome M = TrackMatcher::Classify(AsSource, Candidates);
        std::string SpotifyId;
        if (M.Confidence == MatchConfidence::Matched) {
            SpotifyId = FakeIdToSpotify[M.VideoId];
        }
        std::scoped_lock Lock(Mutex);
        Matches.PutSpotifyFor(Item.Id, SpotifyId);
        if (!SpotifyId.empty()) {
            MatchOutcome Forward;
            Forward.Confidence = MatchConfidence::Matched;
            Forward.VideoId = Item.Id;
            Forward.Score = M.Score;
            Matches.Put("sp:" + SpotifyId, Forward);
            return SpotifyId;
        }
        return std::nullopt;
    }

    /** Takes a snapshot of both sides (before a destructive apply); keeps the last few per pair. */
    std::string WriteSnapshot(const PairState& P, const SideRead& Read, const SyncPlan& Plan) {
        const std::filesystem::path Dir = FileOf("snapshots");
        const std::string Name = std::format("{}-{}.json", P.Id, NowMs());
        const nlohmann::json Doc = {{"version", 1},
                                    {"pair", P.Id},
                                    {"name", P.Name},
                                    {"taken_at", NowUnix()},
                                    {"spotify", ItemsJson(Read.Spotify)},
                                    {"ytm", ItemsJson(Read.Ytm)},
                                    {"baseline", LinksJson(P.Baseline)},
                                    {"plan", PlanJson(Plan)}};
        if (Result<void> R = WriteJsonFile(Dir / Name, Doc); !R) {
            YTM_LOG(LogMigration, Warning, "sync snapshot not written: {}", R.error().ToString());
            return {};
        }
        std::vector<std::filesystem::path> Mine;
        std::error_code Ec;
        FsNoThrow::ForEachEntry(Dir, [&](const std::filesystem::directory_entry& Entry) {
            if (FsNoThrow::ToUtf8(Entry.path().filename()).starts_with(P.Id + "-")) {
                Mine.push_back(Entry.path());
            }
        });
        std::ranges::sort(Mine);
        while (Mine.size() > SnapshotsKept) {
            std::filesystem::remove(Mine.front(), Ec);
            Mine.erase(Mine.begin());
        }
        return Name;
    }

    /**
     * Applies changes in order; returns the ones that worked. Failed adds leave their link out of
     * the baseline (retried next poll); failed removals keep their old link (removed next poll),
     * so a failure can never resurrect a song the user removed.
     */
    std::vector<SyncChange> Apply(const PairState& P, const std::vector<SyncChange>& Changes, const SideRead& Read, std::vector<SyncLink>& InOutBaseline,
                                  const std::vector<SyncLink>& OldBaseline, const std::stop_token& Token, std::string& OutError) {
        std::vector<SyncChange> Done;
        const auto Fail = [&](const SyncChange& C, const Error& E) {
            OutError = E.Message;
            const bool bAdd = C.Op == SyncOp::AddToYtm || C.Op == SyncOp::AddToSpotify;
            if (bAdd) {
                std::erase_if(InOutBaseline, [&](const SyncLink& L) { return L.SpotifyId == C.SpotifyId && L.VideoId == C.VideoId; });
            } else {
                for (const SyncLink& L : OldBaseline) {
                    if ((C.Op == SyncOp::RemoveFromYtm && L.VideoId == C.VideoId) || (C.Op == SyncOp::RemoveFromSpotify && L.SpotifyId == C.SpotifyId)) {
                        InOutBaseline.push_back(L);
                    }
                }
            }
        };
        // Spotify writes go in batches (one call per 40 or 100 ids); YouTube Music likes one by one.
        std::vector<SyncChange> SpotifyAdds;
        std::vector<SyncChange> SpotifyRemoves;
        std::vector<SyncChange> YtmPlaylistAdds;
        for (const SyncChange& C : Changes) {
            if (Token.stop_requested()) {
                break;
            }
            switch (C.Op) {
                case SyncOp::AddToSpotify: SpotifyAdds.push_back(C); continue;
                case SyncOp::RemoveFromSpotify: SpotifyRemoves.push_back(C); continue;
                case SyncOp::AddToYtm:
                    if (!P.bLiked) {
                        YtmPlaylistAdds.push_back(C);
                        continue;
                    }
                    [[fallthrough]];
                case SyncOp::RemoveFromYtm: {
                    if (!Paced(Token)) {
                        break;
                    }
                    Result<void> R;
                    if (P.bLiked) {
                        R = Ytm.SetLiked(C.VideoId, C.Op == SyncOp::AddToYtm, Token);
                    } else {
                        Track Entry;
                        Entry.VideoId = C.VideoId;
                        Entry.SetVideoId = C.SetVideoId;
                        if (Entry.SetVideoId.empty()) {
                            if (const auto It = Read.YtmTracks.find(C.VideoId); It != Read.YtmTracks.end()) {
                                Entry.SetVideoId = It->second.SetVideoId;
                            }
                        }
                        R = Entry.SetVideoId.empty() ? Result<void>(MakeError(ErrorCode::NotFound, "that song is no longer in the YouTube Music playlist"))
                                                     : Ytm.RemoveFromPlaylist(P.YtmPlaylistId, {Entry}, Token);
                    }
                    if (R) {
                        Done.push_back(C);
                    } else {
                        Fail(C, R.error());
                    }
                    continue;
                }
            }
        }
        const auto Batch = [&](std::vector<SyncChange>& List, const std::function<Result<void>(const std::vector<std::string>&)>& Call, const bool bVideoIds) {
            if (List.empty() || Token.stop_requested()) {
                return;
            }
            std::vector<std::string> Ids;
            for (const SyncChange& C : List) {
                Ids.push_back(bVideoIds ? C.VideoId : C.SpotifyId);
            }
            if (Result<void> R = Call(Ids); R) {
                Done.insert(Done.end(), List.begin(), List.end());
            } else {
                for (const SyncChange& C : List) {
                    Fail(C, R.error());
                }
            }
        };
        if (!YtmPlaylistAdds.empty() && Paced(Token)) {
            Batch(YtmPlaylistAdds, [&](const std::vector<std::string>& Ids) { return Ytm.AddToPlaylist(P.YtmPlaylistId, Ids, Token); }, true);
        }
        Batch(SpotifyAdds, [&](const std::vector<std::string>& Ids) { return P.bLiked ? Spotify.SaveTracks(Ids, Token) : Spotify.AddToPlaylist(P.SpotifyPlaylistId, Ids, Token); }, false);
        Batch(SpotifyRemoves, [&](const std::vector<std::string>& Ids) {
            return P.bLiked ? Spotify.RemoveSavedTracks(Ids, Token) : Spotify.RemoveFromPlaylist(P.SpotifyPlaylistId, Ids, Token);
        }, false);
        return Done;
    }

    /** Plans one pair (no writes). */
    Result<std::pair<SyncPlan, SideRead>> PlanPair(PairState& P, const std::optional<SyncStartMode> Setup, const std::stop_token& Token) {
        Result<SideRead> Read = ReadSides(P, Setup.has_value(), Token);
        if (!Read) {
            return std::unexpected(Read.error());
        }
        const SideRead& R = *Read;
        const SyncPlanner::MapFn ToYtm = [&](const SyncItem& I) { return MapToYtm(I, R, Token); };
        const SyncPlanner::MapFn ToSpotify = [&](const SyncItem& I) { return MapToSpotify(I, R, Token); };
        SyncPlan Plan;
        if (!Setup) {
            Plan = SyncPlanner::PlanTwoWay(P.Baseline, R.Spotify, R.Ytm, ToYtm, ToSpotify);
        } else if (*Setup == SyncStartMode::Merge) {
            Plan = SyncPlanner::PlanTwoWay({}, R.Spotify, R.Ytm, ToYtm, ToSpotify); // empty baseline: union, never a removal
        } else {
            Plan = SyncPlanner::PlanFromSource(*Setup == SyncStartMode::SourceIsYtm ? SyncSide::YouTubeMusic : SyncSide::Spotify, R.Spotify, R.Ytm, ToYtm, ToSpotify);
        }
        P.Unmatched = static_cast<int>(Plan.UnmatchedFromSpotify.size() + Plan.UnmatchedFromYtm.size());
        return std::make_pair(std::move(Plan), std::move(*Read));
    }

    /** Applies a plan to a pair (snapshot first when it removes anything). */
    void ApplyPlan(PairState& P, const SyncPlan& Plan, const SideRead& Read, const std::stop_token& Token) {
        if (Plan.Removals() > 0) {
            (void)WriteSnapshot(P, Read, Plan);
        }
        std::vector<SyncLink> Baseline = Plan.NewBaseline;
        std::string Error;
        std::vector<SyncChange> Done = Apply(P, Plan.Changes, Read, Baseline, P.Baseline, Token, Error);
        P.PreviousBaseline = P.Baseline;
        P.Baseline = std::move(Baseline);
        if (!Done.empty()) {
            P.LastApplied = std::move(Done);
        }
        P.Pending.reset();
        P.bPendingIsPreview = false;
        P.LastSyncAt = NowUnix();
        // A write invalidates the cached Spotify read: the next poll reads it again.
        P.SpotifyTotal = -1;
        P.SpotifySnapshot.clear();
        P.Status = Error.empty() ? "idle" : "error";
        P.StatusText = Error.empty() ? (Plan.Changes.empty() ? "Up to date" : std::format("Synced {} changes", Plan.Changes.size()))
                                     : "Some changes failed and will be retried: " + Error;
    }

    /** One poll of every enabled pair (worker). */
    void Poll(const bool bDryRun, const std::stop_token& Token) {
        std::vector<PairState> Work;
        {
            std::scoped_lock Lock(Mutex);
            bPollQueued = false;
            if (!bSyncEnabled && !bDryRun) {
                return;
            }
            if (!Spotify.HasCredentials()) {
                for (PairState& P : Pairs) {
                    P.Status = "paused";
                    P.StatusText = "Spotify isn't connected";
                }
                return;
            }
            const std::string AccountProblem =
                SyncAccountKey != Ytm.AccountKey() ? std::string("This sync belongs to another YouTube Music account. Switch back to it to sync.") : AccountProblemLocked();
            if (!AccountProblem.empty()) {
                for (PairState& P : Pairs) {
                    P.Status = "paused";
                    P.StatusText = AccountProblem;
                }
                SaveSyncLocked();
                return;
            }
            if (Job && bRunning) {
                return; // the migration has the account's request budget; the next tick tries again
            }
            bSyncBusy = true;
            Work = Pairs;
        }
        Publish();
        for (PairState& P : Work) {
            if (Token.stop_requested()) {
                break;
            }
            if (!P.bEnabled || (P.Status == "needs_confirmation" && !bDryRun)) {
                continue;
            }
            Result<std::pair<SyncPlan, SideRead>> Planned = PlanPair(P, std::nullopt, Token);
            if (!Planned) {
                P.Status = "error";
                P.StatusText = Planned.error().Message;
                Commit(P);
                continue;
            }
            SyncPlan& Plan = Planned->first;
            const SideRead& Read = Planned->second;
            if (bDryRun) {
                P.Pending = Plan;
                P.bPendingIsPreview = true;
                P.StatusText = Plan.Changes.empty() ? "Nothing to change" : std::format("Preview: {} to add, {} to remove", Plan.Additions(), Plan.Removals());
                Commit(P);
                continue;
            }
            const bool bEmpty = (Read.Spotify.empty() || Read.Ytm.empty());
            const SyncGuardVerdict Verdict =
                SyncPlanner::CheckGuard(Plan, std::max(Read.Spotify.size(), Read.Ytm.size()), P.Baseline.size(), bEmpty, Options.Guard);
            if (Verdict.bTripped) {
                P.Pending = Plan;
                P.bPendingIsPreview = false;
                P.Status = "needs_confirmation";
                P.StatusText = Verdict.Reason;
                YTM_LOG(LogMigration, Warning, "Sync: the mass-change guard held back a plan ({} removals)", Plan.Removals());
                Commit(P);
                continue;
            }
            ApplyPlan(P, Plan, Read, Token);
            Commit(P);
        }
        {
            std::scoped_lock Lock(Mutex);
            bSyncBusy = false;
            if (!bDryRun) {
                LastPollUnix = NowUnix();
            }
            SaveSyncLocked();
        }
        Publish();
    }

    /** Writes a worked-on pair back (if it still exists). */
    void Commit(const PairState& P) {
        std::scoped_lock Lock(Mutex);
        for (PairState& Live : Pairs) {
            if (Live.Id == P.Id) {
                const bool bEnabledNow = Live.bEnabled;
                Live = P;
                Live.bEnabled = bEnabledNow;
            }
        }
        SaveSyncLocked();
    }

    void TickerLoop(const std::stop_token& Token) {
        while (!Token.stop_requested()) {
            Sleep(Options.TickInterval, Token);
            if (Token.stop_requested()) {
                break;
            }
            bool bDue = false;
            {
                std::scoped_lock Lock(Mutex);
                bDue = bSyncEnabled && !bPollQueued && !bSyncBusy && NowUnix() - LastPollUnix >= static_cast<std::int64_t>(PollMinutes) * 60;
                if (bDue) {
                    bPollQueued = true;
                }
            }
            if (bDue) {
                Worker.Submit([this](std::stop_token T) { Poll(false, T); });
            }
        }
    }
};

MigrationService::MigrationService(MigrationServiceOptions InOptions) {
    Pimpl = std::make_unique<Impl>(std::move(InOptions));
    Pimpl->Spotify.SetRefreshTokenCallback([this](const std::string& Refresh) {
        if (Result<void> Saved = Pimpl->Keys.Save(KeyId, Refresh); !Saved) {
            YTM_LOG(LogMigration, Warning, "the Spotify sign-in could not be stored: {}", Saved.error().ToString());
        }
    });
    Pimpl->LoadAll();
    if (Pimpl->Options.bStartTicker) {
        Pimpl->Ticker = std::jthread([this](const std::stop_token& T) { Pimpl->TickerLoop(T); });
    }
}

MigrationService::~MigrationService() {
    Pimpl->ConnectStop.request_stop();
    if (Pimpl->ConnectThread.joinable()) {
        Pimpl->ConnectThread.request_stop();
        Pimpl->ConnectThread.join();
    }
    if (Pimpl->Ticker.joinable()) {
        Pimpl->Ticker.request_stop();
        Pimpl->Ticker.join();
    }
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->RunStop.request_stop();
    }
}

MigrationSnapshot MigrationService::GetSnapshot() const {
    std::scoped_lock Lock(Pimpl->Mutex);
    return Pimpl->SnapshotLocked();
}

// --- Spotify connection ---

void MigrationService::ConnectSpotify(const std::string& ClientId, const std::uint16_t Port, std::function<bool(const std::string&)> OpenBrowser,
                                      std::function<void(Result<void>)> Done) {
    Impl& I = *Pimpl;
    if (!SpotifyClient::IsValidClientId(ClientId)) {
        if (Done) {
            Done(MakeError(ErrorCode::InvalidArgument, "The Spotify client id should be 32 characters (0-9, a-f). Copy it from your app in the Spotify developer dashboard."));
        }
        return;
    }
    {
        std::scoped_lock Lock(I.Mutex);
        if (I.bConnecting) {
            if (Done) {
                Done(MakeError(ErrorCode::InvalidState, "A Spotify sign-in is already waiting in your browser"));
            }
            return;
        }
        I.bConnecting = true;
        I.ConnectStop = std::stop_source();
    }
    if (I.ConnectThread.joinable()) {
        I.ConnectThread.join();
    }
    I.Publish();
    const std::stop_token Stop = I.ConnectStop.get_token();
    I.ConnectThread = std::jthread([this, ClientId, Port, Stop, OpenBrowser = std::move(OpenBrowser), Done = std::move(Done)](const std::stop_token& ThreadStop) {
        Impl& I = *Pimpl;
        std::stop_source Local;
        std::stop_callback A(Stop, [&Local] { Local.request_stop(); });
        std::stop_callback B(ThreadStop, [&Local] { Local.request_stop(); });
        const auto Run = [&]() -> Result<void> {
            Result<std::string> Verifier = Pkce::MakeVerifier();
            Result<std::string> State = Pkce::MakeState();
            // Wiped on every way out (a failed bind, no browser, a failed wait), not only after
            // the exchange (ADR-0238).
            struct WipeOnExit {
                Result<std::string>& Secret;
                ~WipeOnExit() {
                    if (Secret) {
                        ApiKeyStore::WipeSecret(*Secret);
                    }
                }
            } WipeVerifier{Verifier};
            if (!Verifier || !State) {
                return MakeError(ErrorCode::CryptoError, "the system random number generator failed");
            }
            Result<std::unique_ptr<OAuthLoopbackListener>> Listener = OAuthLoopbackListener::Bind({.Port = Port, .ExpectedState = *State});
            if (!Listener) {
                return std::unexpected(Listener.error());
            }
            const std::string Redirect = (*Listener)->GetRedirectUri();
            const std::string Url = I.Spotify.BuildAuthorizeUrl(ClientId, Redirect, Pkce::ChallengeS256(*Verifier), *State);
            if (!OpenBrowser || !OpenBrowser(Url)) {
                return MakeError(ErrorCode::InvalidState, "The browser couldn't be opened for the Spotify sign-in");
            }
            Result<std::string> Code = (*Listener)->WaitForCode(Local.get_token());
            if (!Code) {
                return std::unexpected(Code.error());
            }
            Result<void> Exchanged = I.Spotify.ExchangeCode(ClientId, *Code, Redirect, *Verifier, Local.get_token());
            ApiKeyStore::WipeSecret(*Code);
            if (!Exchanged) {
                return Exchanged;
            }
            Result<SpotifyProfile> Me = I.Spotify.GetMe(Local.get_token());
            if (!Me) {
                return std::unexpected(Me.error());
            }
            std::scoped_lock Lock(I.Mutex);
            I.SpotifyClientId = ClientId;
            I.SpotifyName = Me->DisplayName;
            I.SpotifyUserId = Me->UserId;
            I.SaveSpotifyLocked();
            return {};
        };
        Result<void> Outcome = Run();
        if (!Outcome) {
            I.Spotify.Clear();
            if (I.Keys.HasKey(KeyId)) {
                // A failed new sign-in leaves an earlier stored one in place.
                if (Result<std::string> Old = I.Keys.Load(KeyId); Old) {
                    std::scoped_lock Lock(I.Mutex);
                    if (!I.SpotifyClientId.empty()) {
                        I.Spotify.SetCredentials(I.SpotifyClientId, *Old);
                    }
                    ApiKeyStore::WipeSecret(*Old);
                }
            }
            YTM_LOG(LogMigration, Info, "Spotify sign-in did not complete ({})", ErrorCodeToString(Outcome.error().Code));
        } else {
            YTM_LOG(LogMigration, Info, "Spotify connected");
        }
        {
            std::scoped_lock Lock(I.Mutex);
            I.bConnecting = false;
        }
        I.Publish();
        if (Done) {
            Done(std::move(Outcome));
        }
    });
}

void MigrationService::CancelConnect() {
    std::scoped_lock Lock(Pimpl->Mutex);
    Pimpl->ConnectStop.request_stop();
}

void MigrationService::DisconnectSpotify(std::function<void(Result<void>)> Done) {
    Impl& I = *Pimpl;
    I.Worker.Submit([this, Done = std::move(Done)](std::stop_token) {
        Impl& I = *Pimpl;
        I.Spotify.Clear();
        Result<void> Removed = I.Keys.Remove(KeyId);
        {
            std::scoped_lock Lock(I.Mutex);
            I.SpotifyName.clear();
            I.SpotifyUserId.clear();
            I.SaveSpotifyLocked();
            I.bSyncEnabled = false;
            for (PairState& P : I.Pairs) {
                P.Status = "paused";
                P.StatusText = "Spotify was disconnected";
            }
            I.SaveSyncLocked();
            if (I.Source.Origin == SourceOrigin::SpotifyApi) {
                I.Source = {};
            }
        }
        I.Publish();
        if (Done) {
            Done(std::move(Removed));
        }
    });
}

// --- Source ---

void MigrationService::LoadFromSpotify(std::function<void(Result<MigrationSourceSummary>)> Done) {
    Pimpl->Worker.Submit([this, Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        {
            std::scoped_lock Lock(I.Mutex);
            I.bLoadingSource = true;
            I.SourceProgress = "Reading your Spotify library";
        }
        I.Publish();
        const auto Run = [&]() -> Result<SourceLibrary> {
            Result<SpotifyProfile> Me = I.Spotify.GetMe(Token);
            if (!Me) {
                return std::unexpected(Me.error());
            }
            SourceLibrary Lib;
            Lib.Origin = SourceOrigin::SpotifyApi;
            Result<std::vector<SourceTrack>> Liked = I.Spotify.GetSavedTracks(Token, [&](const int Read, const int Total) {
                {
                    std::scoped_lock Lock(I.Mutex);
                    I.SourceProgress = std::format("Reading Liked Songs ({} of {})", Read, Total);
                }
                I.Publish();
            });
            if (!Liked) {
                return std::unexpected(Liked.error());
            }
            Lib.Liked = std::move(*Liked);
            Result<std::vector<SourcePlaylist>> Lists = I.Spotify.GetPlaylists(Me->UserId, Token);
            if (!Lists) {
                return std::unexpected(Lists.error());
            }
            int N = 0;
            for (SourcePlaylist& P : *Lists) {
                ++N;
                if (!P.bOwned) {
                    P.bItemsReadable = false; // development mode withholds them; the export has them
                    continue;
                }
                {
                    std::scoped_lock Lock(I.Mutex);
                    I.SourceProgress = std::format("Reading playlists ({} of {})", N, Lists->size());
                }
                I.Publish();
                if (Result<void> R = I.Spotify.GetPlaylistItems(P, Token); !R) {
                    return std::unexpected(R.error());
                }
            }
            Lib.Playlists = std::move(*Lists);
            Result<std::vector<SourceAlbum>> Albums = I.Spotify.GetSavedAlbums(Token);
            if (!Albums) {
                return std::unexpected(Albums.error());
            }
            Lib.Albums = std::move(*Albums);
            Result<std::vector<SourceArtist>> Artists = I.Spotify.GetFollowedArtists(Token);
            if (!Artists) {
                return std::unexpected(Artists.error());
            }
            Lib.Artists = std::move(*Artists);
            std::scoped_lock Lock(I.Mutex);
            I.SpotifyUserId = Me->UserId;
            I.SpotifyName = Me->DisplayName;
            I.SaveSpotifyLocked();
            return Lib;
        };
        Result<SourceLibrary> Lib = Run();
        Result<MigrationSourceSummary> Out = MakeError(ErrorCode::Unknown, "");
        {
            std::scoped_lock Lock(I.Mutex);
            I.bLoadingSource = false;
            I.SourceProgress.clear();
            if (Lib) {
                I.Source = std::move(*Lib);
                Out = I.SnapshotLocked().Source;
            } else {
                Out = std::unexpected(Lib.error());
            }
        }
        I.Publish();
        if (Done) {
            Done(std::move(Out));
        }
    });
}

void MigrationService::ImportExport(std::vector<std::filesystem::path> FilesOrFolder, std::function<void(Result<MigrationSourceSummary>)> Done) {
    Pimpl->Worker.Submit([this, Files = std::move(FilesOrFolder), Done = std::move(Done)](std::stop_token) {
        Impl& I = *Pimpl;
        Result<SourceLibrary> Lib = SpotifyExport::Import(Files);
        Result<MigrationSourceSummary> Out = MakeError(ErrorCode::Unknown, "");
        {
            std::scoped_lock Lock(I.Mutex);
            if (Lib) {
                I.Source = std::move(*Lib);
                Out = I.SnapshotLocked().Source;
            } else {
                Out = std::unexpected(Lib.error());
            }
        }
        I.Publish();
        if (Done) {
            Done(std::move(Out));
        }
    });
}

// --- Migration ---

void MigrationService::StartMigration(const MigrationSelection& Selection, std::function<void(Result<void>)> Done) {
    Impl& I = *Pimpl;
    Result<void> Outcome;
    {
        std::scoped_lock Lock(I.Mutex);
        if (I.Job && (I.Job->Phase == MigrationPhase::Matching || I.Job->Phase == MigrationPhase::Writing)) {
            Outcome = MakeError(ErrorCode::InvalidState, "A migration is still in progress. Resume or cancel it first.");
        } else if (I.Source.Origin == SourceOrigin::None) {
            Outcome = MakeError(ErrorCode::InvalidState, "Connect Spotify or import your Spotify data first.");
        } else if (!I.Ytm.IsSignedIn()) {
            Outcome = MakeError(ErrorCode::NotSignedIn, "Sign in to YouTube Music first.");
        } else {
            I.Job = MigrationJob::Create(I.Source, Selection, I.Ytm.AccountKey(), NowUnix());
            if (I.Job->Tracks.empty() && I.Job->Albums.empty() && I.Job->Artists.empty()) {
                I.Job.reset();
                Outcome = MakeError(ErrorCode::InvalidArgument, "Nothing to migrate in that selection.");
            } else {
                I.SaveJobLocked();
                YTM_LOG(LogMigration, Info, "Migration started: {} songs, {} playlists, {} albums, {} artists", I.Job->Tracks.size(), I.Job->Playlists.size(),
                        I.Job->Albums.size(), I.Job->Artists.size());
            }
        }
    }
    if (Outcome) {
        I.QueueJob();
    }
    I.Publish();
    if (Done) {
        Done(std::move(Outcome));
    }
}

void MigrationService::Pause() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->Job) {
            return;
        }
        Pimpl->Job->bPaused = true;
        Pimpl->RunStop.request_stop();
        Pimpl->SaveJobLocked();
    }
    Pimpl->Publish();
}

void MigrationService::Resume() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->Job || (Pimpl->Job->Phase != MigrationPhase::Matching && Pimpl->Job->Phase != MigrationPhase::Writing)) {
            return;
        }
        Pimpl->Job->bPaused = false;
        Pimpl->SaveJobLocked();
    }
    Pimpl->QueueJob();
    Pimpl->Publish();
}

void MigrationService::Cancel() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->Job) {
            return;
        }
        Pimpl->Job->Phase = MigrationPhase::Cancelled;
        Pimpl->Job->bPaused = false;
        Pimpl->RunStop.request_stop();
        Pimpl->SaveJobLocked();
    }
    Pimpl->Publish();
}

void MigrationService::ClearJob() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (Pimpl->bRunning || (Pimpl->Job && (Pimpl->Job->Phase == MigrationPhase::Matching || Pimpl->Job->Phase == MigrationPhase::Writing))) {
            return;
        }
        Pimpl->Job.reset();
        Pimpl->SaveJobLocked();
    }
    Pimpl->Publish();
}

std::vector<MigrationReviewItem> MigrationService::GetReviewItems(const std::size_t Limit) const {
    std::scoped_lock Lock(Pimpl->Mutex);
    std::vector<MigrationReviewItem> Uncertain;
    std::vector<MigrationReviewItem> Missing;
    if (!Pimpl->Job) {
        return {};
    }
    for (const auto& [Key, Song] : Pimpl->Job->Tracks) {
        const std::optional<MatchOutcome> M = Pimpl->Matches.Get(Key);
        if (!M || M->bSkipped || M->bUserChosen) {
            continue;
        }
        if (M->Confidence != MatchConfidence::Uncertain && M->Confidence != MatchConfidence::NotFound) {
            continue;
        }
        MigrationReviewItem R{Key, Song.Title, Song.ArtistsText(), Song.Album, Song.DurationMs, M->Confidence, M->Candidates};
        (M->Confidence == MatchConfidence::Uncertain ? Uncertain : Missing).push_back(std::move(R));
    }
    Uncertain.insert(Uncertain.end(), Missing.begin(), Missing.end());
    if (Uncertain.size() > Limit) {
        Uncertain.resize(Limit);
    }
    return Uncertain;
}

Result<void> MigrationService::ResolveReview(const std::string& Key, const std::string& VideoId) {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->Job || !Pimpl->Job->Tracks.contains(Key)) {
            return MakeError(ErrorCode::NotFound, "that song isn't in the migration");
        }
        if (!VideoId.empty() && !IsValidVideoId(VideoId)) {
            return MakeError(ErrorCode::InvalidArgument, "invalid video id");
        }
        Pimpl->Matches.PutUserChoice(Key, VideoId, VideoId.empty());
        Pimpl->Job->FailedKeys.erase(Key);
        (void)Pimpl->Matches.Save();
    }
    Pimpl->Publish();
    return {};
}

void MigrationService::SearchForReview(const std::string& Key, const std::string& Query, std::function<void(Result<std::vector<MatchCandidate>>)> Done) {
    Pimpl->Worker.Submit([this, Key, Query = CleanText(Query, 150), Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        SourceTrack Song;
        {
            std::scoped_lock Lock(I.Mutex);
            if (I.Job && I.Job->Tracks.contains(Key)) {
                Song = I.Job->Tracks.at(Key);
            }
        }
        Result<std::vector<MatchCandidate>> Out = std::vector<MatchCandidate>{};
        if (Query.empty()) {
            Out = MakeError(ErrorCode::InvalidArgument, "type something to search for");
        } else if (!I.Paced(Token)) {
            Out = MakeError(ErrorCode::Cancelled, "stopped");
        } else if (Result<std::vector<Track>> Found = I.Ytm.SearchSongs(Query, Token); !Found) {
            Out = std::unexpected(Found.error());
        } else {
            Out = TrackMatcher::Classify(Song, *Found).Candidates;
        }
        if (Done) {
            Done(std::move(Out));
        }
    });
}

void MigrationService::ApplyReview() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (!Pimpl->Job || (Pimpl->Job->Phase != MigrationPhase::Review && Pimpl->Job->Phase != MigrationPhase::Done)) {
            return;
        }
        Pimpl->Job->Phase = MigrationPhase::Writing;
        Pimpl->Job->bPaused = false;
        Pimpl->SaveJobLocked();
    }
    Pimpl->QueueJob();
    Pimpl->Publish();
}

// --- Sync ---

void MigrationService::PreviewSyncSetup(const SyncStartMode Mode, std::vector<SyncPairSetup> Setup, std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, Mode, Setup = std::move(Setup), Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        const auto Run = [&]() -> Result<void> {
            if (!I.Spotify.HasCredentials()) {
                return MakeError(ErrorCode::NotSignedIn, "Connect Spotify first: the sync needs to read and write it.");
            }
            if (Setup.empty()) {
                return MakeError(ErrorCode::InvalidArgument, "Choose at least one thing to sync.");
            }
            std::vector<PairState> Planned;
            int N = 0;
            for (const SyncPairSetup& S : Setup) {
                PairState P;
                P.bLiked = S.bLikedSongs;
                P.Id = S.bLikedSongs ? "liked" : std::format("pl-{}", ++N);
                P.Name = S.bLikedSongs ? "Liked Songs" : CleanText(S.Name.empty() ? "Playlist" : S.Name, 200);
                P.SpotifyPlaylistId = S.SpotifyPlaylistId;
                P.YtmPlaylistId = S.YtmPlaylistId;
                if (!P.bLiked && (!IsValidSpotifyId(P.SpotifyPlaylistId) || P.YtmPlaylistId.empty())) {
                    return MakeError(ErrorCode::InvalidArgument, "Pick a playlist on both sides.");
                }
                if (std::ranges::any_of(Planned, [&](const PairState& Q) { return Q.Id == P.Id; })) {
                    continue;
                }
                Result<std::pair<SyncPlan, Impl::SideRead>> Plan = I.PlanPair(P, Mode, Token);
                if (!Plan) {
                    return std::unexpected(Plan.error());
                }
                P.Pending = std::move(Plan->first);
                P.Status = "preview";
                P.StatusText = std::format("{} to add, {} to remove", P.Pending->Additions(), P.Pending->Removals());
                Planned.push_back(std::move(P));
            }
            std::scoped_lock Lock(I.Mutex);
            I.SetupMode = Mode;
            I.SetupPairs = std::move(Planned);
            (void)I.Matches.Save();
            return {};
        };
        Result<void> Outcome = Run();
        I.Publish();
        if (Done) {
            Done(std::move(Outcome));
        }
    });
}

void MigrationService::ConfirmSyncSetup(std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        std::vector<PairState> Setup;
        {
            std::scoped_lock Lock(I.Mutex);
            if (!I.SetupMode) {
                if (Done) {
                    Done(MakeError(ErrorCode::InvalidState, "Nothing to confirm: preview the sync first."));
                }
                return;
            }
            Setup = I.SetupPairs;
            I.bSyncBusy = true;
        }
        I.Publish();
        std::string Error;
        for (PairState& P : Setup) {
            // Re-plan right before applying: what is applied is exactly what was previewed, or the
            // confirmation is refused if either side changed in between (matches are cached now).
            const SyncPlan Previewed = *P.Pending;
            PairState Fresh = P;
            Fresh.Pending.reset();
            Result<std::pair<SyncPlan, Impl::SideRead>> Again = I.PlanPair(Fresh, I.SetupModeCopy(), Token);
            if (!Again) {
                Error = Again.error().Message;
                break;
            }
            const auto Signature = [](const SyncPlan& Plan) {
                std::vector<std::string> Out;
                for (const SyncChange& C : Plan.Changes) {
                    Out.push_back(std::format("{}|{}|{}", SyncPlanner::OpName(C.Op), C.SpotifyId, C.VideoId));
                }
                std::ranges::sort(Out);
                return Out;
            };
            if (Signature(Again->first) != Signature(Previewed)) {
                Error = "Something changed on one side since the preview. Preview again to see what would change now.";
                break;
            }
            P.SpotifyItems = Fresh.SpotifyItems;
            I.ApplyPlan(P, Previewed, Again->second, Token);
            P.Status = "idle";
        }
        {
            std::scoped_lock Lock(I.Mutex);
            I.bSyncBusy = false;
            if (Error.empty()) {
                for (PairState& P : Setup) {
                    std::erase_if(I.Pairs, [&](const PairState& Q) { return Q.Id == P.Id; });
                    I.Pairs.push_back(std::move(P));
                }
                I.SetupMode.reset();
                I.SetupPairs.clear();
                I.bSyncEnabled = true;
                I.SyncAccountKey = I.Ytm.AccountKey();
                I.SyncSpotifyUserId = I.SpotifyUserId;
                I.LastPollUnix = NowUnix();
                YTM_LOG(LogMigration, Info, "Two-way sync turned on for {} pairs", I.Pairs.size());
            }
            I.SaveSyncLocked();
        }
        I.Publish();
        if (Done) {
            Done(Error.empty() ? Result<void>{} : Result<void>(MakeError(ErrorCode::HttpError, Error)));
        }
    });
}

void MigrationService::DiscardSyncSetup() {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->SetupMode.reset();
        Pimpl->SetupPairs.clear();
    }
    Pimpl->Publish();
}

void MigrationService::SetSyncEnabled(const bool bEnabled) {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        if (bEnabled && Pimpl->Pairs.empty()) {
            return; // turning sync on without a confirmed setup is never possible
        }
        Pimpl->bSyncEnabled = bEnabled;
        if (bEnabled) {
            Pimpl->SyncAccountKey = Pimpl->SyncAccountKey.empty() ? Pimpl->Ytm.AccountKey() : Pimpl->SyncAccountKey;
            Pimpl->SyncSpotifyUserId = Pimpl->SyncSpotifyUserId.empty() ? Pimpl->SpotifyUserId : Pimpl->SyncSpotifyUserId;
            for (PairState& P : Pimpl->Pairs) {
                if (P.Status == "paused") {
                    P.Status = "idle";
                    P.StatusText.clear();
                }
            }
        }
        Pimpl->SaveSyncLocked();
    }
    Pimpl->Publish();
}

void MigrationService::SetPollMinutes(const int Minutes) {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        Pimpl->PollMinutes = std::clamp(Minutes, 5, 1440);
        Pimpl->SaveSyncLocked();
    }
    Pimpl->Publish();
}

void MigrationService::SyncNow(std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, Done = std::move(Done)](std::stop_token Token) {
        {
            std::scoped_lock Lock(Pimpl->Mutex);
            if (!Pimpl->bSyncEnabled) {
                if (Done) {
                    Done(MakeError(ErrorCode::InvalidState, "Two-way sync is off"));
                }
                return;
            }
        }
        Pimpl->Poll(false, Token);
        if (Done) {
            Done({});
        }
    });
}

void MigrationService::PreviewSyncNow(std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, Done = std::move(Done)](std::stop_token Token) {
        Pimpl->Poll(true, Token);
        if (Done) {
            Done({});
        }
    });
}

void MigrationService::ResolvePending(const std::string& PairId, const bool bApply, std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, PairId, bApply, Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        std::optional<PairState> P;
        {
            std::scoped_lock Lock(I.Mutex);
            for (const PairState& Q : I.Pairs) {
                if (Q.Id == PairId && Q.Pending) {
                    P = Q;
                }
            }
        }
        if (!P) {
            if (Done) {
                Done(MakeError(ErrorCode::NotFound, "Nothing is waiting for confirmation there"));
            }
            return;
        }
        if (!bApply) {
            P->Pending.reset();
            P->bPendingIsPreview = false;
            if (P->Status == "needs_confirmation") {
                P->Status = "paused";
                P->StatusText = "Paused: you declined a large change. Set the pair up again with a source of truth, or remove it.";
                P->bEnabled = false;
            }
            {
                std::scoped_lock Lock(I.Mutex);
                for (PairState& Live : I.Pairs) {
                    if (Live.Id == P->Id) {
                        Live = *P;
                    }
                }
                I.SaveSyncLocked();
            }
            I.Publish();
            if (Done) {
                Done({});
            }
            return;
        }
        // A plan computed for one pair of accounts is never applied to another.
        if (const std::string Problem = I.AccountProblem(); !Problem.empty()) {
            if (Done) {
                Done(MakeError(ErrorCode::InvalidState, Problem));
            }
            return;
        }
        // Apply what the user saw, against a fresh read (an entry id may have changed since).
        const SyncPlan Plan = *P->Pending;
        Result<Impl::SideRead> Read = I.ReadSides(*P, true, Token);
        if (!Read) {
            if (Done) {
                Done(std::unexpected(Read.error()));
            }
            return;
        }
        I.ApplyPlan(*P, Plan, *Read, Token);
        I.Commit(*P);
        I.Publish();
        if (Done) {
            Done({});
        }
    });
}

void MigrationService::UndoLastSync(const std::string& PairId, std::function<void(Result<void>)> Done) {
    Pimpl->Worker.Submit([this, PairId, Done = std::move(Done)](std::stop_token Token) {
        Impl& I = *Pimpl;
        std::optional<PairState> P;
        {
            std::scoped_lock Lock(I.Mutex);
            for (const PairState& Q : I.Pairs) {
                if (Q.Id == PairId && !Q.LastApplied.empty()) {
                    P = Q;
                }
            }
        }
        if (!P) {
            if (Done) {
                Done(MakeError(ErrorCode::NotFound, "There is nothing to undo for that pair"));
            }
            return;
        }
        if (const std::string Problem = I.AccountProblem(); !Problem.empty()) {
            if (Done) {
                Done(MakeError(ErrorCode::InvalidState, Problem));
            }
            return;
        }
        Result<Impl::SideRead> Read = I.ReadSides(*P, true, Token);
        if (!Read) {
            if (Done) {
                Done(std::unexpected(Read.error()));
            }
            return;
        }
        const std::vector<SyncChange> Inverse = SyncPlanner::Inverse(P->LastApplied);
        SyncPlan Plan;
        Plan.Changes = Inverse;
        (void)I.WriteSnapshot(*P, *Read, Plan);
        std::vector<SyncLink> Baseline = P->PreviousBaseline;
        std::string Error;
        I.Apply(*P, Inverse, *Read, Baseline, P->Baseline, Token, Error);
        P->Baseline = P->PreviousBaseline;
        P->LastApplied.clear();
        P->SpotifyTotal = -1;
        P->SpotifySnapshot.clear();
        P->Status = Error.empty() ? "idle" : "error";
        P->StatusText = Error.empty() ? "The last sync was undone" : "Undo was incomplete: " + Error;
        I.Commit(*P);
        I.Publish();
        if (Done) {
            Done(Error.empty() ? Result<void>{} : Result<void>(MakeError(ErrorCode::HttpError, Error)));
        }
    });
}

void MigrationService::RemovePair(const std::string& PairId) {
    {
        std::scoped_lock Lock(Pimpl->Mutex);
        std::erase_if(Pimpl->Pairs, [&](const PairState& P) { return P.Id == PairId; });
        if (Pimpl->Pairs.empty()) {
            Pimpl->bSyncEnabled = false;
        }
        Pimpl->SaveSyncLocked();
    }
    Pimpl->Publish();
}

} // namespace unsignedhx
