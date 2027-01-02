#include "engine/Public/Api/EngineApi.h"

#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>

#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Auth/AccountFiles.h"
#include "engine/Public/Cache/ArtworkIdentity.h"
#include "engine/Public/Cache/DetailPageCache.h"
#include "engine/Public/Cache/PageCache.h"
#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/Cache/ThumbnailCache.h"
#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/AwaitCompletion.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/IdentityBoundFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/SafeFs.h"
#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/Assistant/AssistantService.h"
#include "engine/Public/History/HistoryBackfill.h"
#include "engine/Public/LinerNotes/LinerNotes.h"
#include "engine/Public/Stats/StatsService.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Connect/ConnectGroupStore.h"
#include "engine/Public/Connect/EngineConnectPlayer.h"
#include "engine/Public/Jam/EngineJamPlayer.h"
#include "engine/Public/Jam/JamIdentity.h"
#include "engine/Public/Jam/JamTransport.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Library/LibraryEdits.h"
#include "engine/Public/Library/LibrarySyncScheduler.h"
#include "engine/Public/Lyrics/LrclibProvider.h"
#include "engine/Public/Lyrics/LyricsCache.h"
#include "engine/Public/Lyrics/LyricsOffsetStore.h"
#include "engine/Public/Lyrics/LyricsService.h"
#include "engine/Public/Lyrics/YtmPlainProvider.h"
#include "engine/Public/Lyrics/YtmTimedProvider.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Api/IAndroidHost.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "engine/Public/Net/SystemProxy.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Net/NetworkPolicy.h"
#include "engine/Public/Net/PlatformNetConfig.h"
#include "engine/Public/Playback/FallbackBackend.h"
#include "engine/Public/Playback/NativeBackend.h"
#include "engine/Public/Playback/PlaybackReporter.h"
#include "engine/Public/Playback/SleepTimer.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "engine/Public/Stream/StreamSource.h"

namespace unsignedhx {

namespace {
    PlayEndReason ToHistoryReason(const InstanceEndReason Reason) {
        switch (Reason) {
            case InstanceEndReason::Completed: return PlayEndReason::Completed;
            case InstanceEndReason::Skipped: return PlayEndReason::Skipped;
            case InstanceEndReason::Replaced: return PlayEndReason::Replaced;
            case InstanceEndReason::Stopped: return PlayEndReason::Stopped;
            case InstanceEndReason::Error: return PlayEndReason::Error;
        }
        return PlayEndReason::Stopped;
    }

    /** System trust anchors (ADR-0288) and the network's proxy (SystemProxy.h) from the host. User CAs never come through here. */
    void ApplyHostNetConfig(IAndroidHost& Host) {
        if (Result<std::vector<std::vector<std::uint8_t>>> Roots = Host.SystemCaRoots(); Roots && !Roots->empty()) {
            int Skipped = 0;
            std::string Pem = PlatformNetConfig::DerCertificatesToPem(*Roots, Skipped);
            YTM_LOG(LogNet, Info, "Trusting {} system CA roots{}", Roots->size() - static_cast<std::size_t>(Skipped),
                    Skipped ? std::format(" ({} malformed skipped)", Skipped) : std::string());
            PlatformNetConfig::SetCaBundlePem(std::move(Pem));
        } else {
            // Fail closed: with no anchors OpenSSL trusts nothing and every TLS request fails.
            YTM_LOG(LogNet, Error, "No system CA roots from the platform ({}); TLS will fail", Roots ? std::string("empty list") : Roots.error().ToString());
            PlatformNetConfig::SetCaBundlePem({});
        }
        SystemProxy::SetHost(Host.DefaultProxy());
    }
} // namespace

/**
 * Everything the engine owns. Declaration order is destruction order reversed: the task
 * pool and the controller go first, so nothing runs against a destroyed component.
 */
struct Engine::Impl {
    EngineOptions Options;
    EventBus Bus;

    // --- Network + account ---
    HttpClient Http{DefaultUserAgent};
    ContextBootstrap Bootstrap{Http, Paths::GetCacheDir() / "innertube_context.json"};
    InnerTubeClient InnerTube{Http, Bootstrap};
    CredentialStore Credentials{Paths::GetNoBackupDir() / "cookies.bin"};
    MusicApi Api{InnerTube};
    /** The platform services (Android); null on the desktop (v21, ADR-0251). */
    std::shared_ptr<IAndroidHost> Host;
    /** Polling on the desktop, host-driven with a Host. Built first thing in Create. */
    std::unique_ptr<NetworkMonitor> Network;

    // --- Streams ---
    JsSandbox Sandbox{JsSandbox::DefaultExePath()};
    CipherSolver Solver{Sandbox, CipherSolver::DefaultSolverDir(), Paths::GetCacheDir() / "player"};
    StreamResolver Resolver{Http, InnerTube, Solver, Paths::GetCacheDir() / "player"};

    // --- Caches + library ---
    ThumbnailCache Thumbnails{Paths::GetCacheDir() / "thumbnails", [this](const std::string& Url, const std::stop_token& Token) -> Result<std::string> {
                                  Result<HttpResponse> R = Http.Send(HttpRequest{.Url = Url, .MaxResponseBytes = 8 * 1024 * 1024}, Token);
                                  if (!R) {
                                      return std::unexpected(R.error());
                                  }
                                  if (R->Status != 200) {
                                      return MakeError(ErrorCode::HttpError, "thumbnail fetch failed", static_cast<int>(R->Status));
                                  }
                                  return std::move(R->Body);
                              }};
    std::unique_ptr<AudioCacheManager> AudioCache;
    /** Bound to the active identity's file in Create (and on every switch). */
    LibraryCacheManager Library{Paths::GetDataDir() / "metadata.json"};
    /** v14: the last first page of every shelf page, per identity (ADR-0181). Bound in Create and on every switch. */
    PageCache Pages;
    /** v19: the last album and artist pages opened, per identity (ADR-0211). Bound with Pages. */
    DetailPageCache Details;
    std::unique_ptr<ILibrarySource> LibrarySource = MakeMusicApiLibrarySource(Api);
    SyncService Sync{*LibrarySource, Library};
    /**
     * When the library syncs and the one worker every sync job runs on (ADR-0170). Built in
     * Create; stopped first in ~Engine. Declared after Sync and Library, so it goes before them.
     */
    std::unique_ptr<LibrarySyncScheduler> Scheduler;
    /** The active identity's listening history; swapped on a switch. Read it through CurrentHistory(). */
    std::shared_ptr<HistoryRecorder> History;
    /** Guards History (the pointer, not the recorder: HistoryRecorder is thread-safe). */
    std::mutex HistoryMutex;

    // --- Lyrics (Phase 8) ---
    /** Provider-chain results on disk (cache/lyrics). */
    Lyrics::LyricsCache LyricsDiskCache{Paths::GetCacheDir() / "lyrics"};
    /** The user's per-track nudges (roaming: survives cache clears). */
    Lyrics::LyricsOffsetStore LyricsOffsets{Paths::GetDataDir() / "lyrics_offsets.json"};
    /** (a) YouTube Music timed lyrics, as ANDROID_MUSIC (ADR-0041). */
    Lyrics::YtmTimedProvider LyricsYtmTimed{[this](const std::string& BrowseId, const std::int64_t DurationMs, const std::stop_token& Token) {
        return Api.GetTimedLyrics(BrowseId, DurationMs, Token);
    }};
    /** (b) LRCLIB (ADR-0042); on/off from EngineOptions::bLyricsLrclib. */
    Lyrics::LrclibProvider LyricsLrclib{[this](const HttpRequest& Request, const std::stop_token& Token) { return Http.Send(Request, Token); }};
    /** (c) YouTube Music plain lyrics. */
    Lyrics::YtmPlainProvider LyricsYtmPlain{[this](const std::string& BrowseId, const std::stop_token& Token) { return Api.GetLyrics(BrowseId, Token); }};
    /** Cache + chain + nudge. */
    Lyrics::LyricsService LyricsPipeline{LyricsDiskCache, LyricsOffsets, {&LyricsYtmTimed, &LyricsLrclib, &LyricsYtmPlain}};

    // --- Updates (9.10.3): GitHub Releases, notify only ---
    UpdateChecker Updates{[this](const HttpRequest& Request, const std::stop_token& Token) { return Http.Send(Request, Token); },
                          Paths::GetDataDir() / "update_check.json", EngineVersion};

    // --- Playback ---
    QueueModel Queue;
    std::unique_ptr<NativeBackend> Native;
    /** Created on first use (GetFallback); destroyed by SignOut. Guarded by FallbackMutex. */
    std::unique_ptr<FallbackBackend> Fallback;
    /** Guards Fallback and bFallbackBlocked. */
    std::mutex FallbackMutex;
    /** True while SignOut wipes the WebView2 profile: GetFallback returns nullptr. */
    bool bFallbackBlocked = false;
    // --- Visualizer (v12) ---
    /** Turns the tap's samples into levels; used by one caller at a time (SpectrumBusy). */
    SpectrumAnalyzer Analyzer;
    /** Set while a GetAudioSpectrum call runs: only the caller that sets it touches Analyzer. */
    std::atomic_flag SpectrumBusy;
    /** When GetAudioSpectrum last ran (frame interval for the smoothing). Guarded by SpectrumBusy. */
    std::chrono::steady_clock::time_point LastSpectrumAt{};
    /** Guards PublishedSpectrum: held only for one struct copy, never during the FFT (ADR-0234). */
    std::mutex PublishedSpectrumMutex;
    /** The last finished frame, which a caller that loses SpectrumBusy gets instead of reading Analyzer mid-update. */
    AudioSpectrum PublishedSpectrum;
    PlaybackReporter Reporter{[this](const std::string& Url) { return InnerTube.SendStatsPing(Url); }};

    // --- State ---
    mutable std::mutex StateMutex;
    std::optional<AccountInfo> Account;
    BackendDecision Decision;
    /** The index and the snapshot its hits point into: always swapped together. */
    std::shared_ptr<const LibrarySnapshot> SearchSnapshot = std::make_shared<LibrarySnapshot>();
    std::shared_ptr<const SearchEngine> Search = std::make_shared<SearchEngine>(SearchSnapshot->Playlists);
    std::atomic<std::uint64_t> LastQueueRevision{0};
    /** A history import is running (only one at a time). */
    std::atomic<bool> bHistoryImportRunning{false};
    /** Serialises identity switches (SwitchIdentity, the stale-identity fallback, sign-in/out resets). */
    std::mutex IdentityMutex;
    /**
     * queue.json of the active identity. One writer at a time, and never across a switch: the
     * throttled resume save runs on the pool beside the switch (ADR-0225).
     */
    IdentityBoundFile QueueFile;
    /** v16: the song playing or paused last and where (saved in queue.json "resume"; guarded by StateMutex). */
    std::string ResumeVideoId;
    /** v16: its position in ms (guarded by StateMutex). */
    std::int64_t ResumeMs = 0;
    /** v16: when the resume point was last written (throttles saves while playing; guarded by StateMutex). */
    std::chrono::steady_clock::time_point LastResumeSave{};
    /** v16: the state the resume point was last seen in (a pause saves at once; guarded by StateMutex). */
    PlayerState LastResumeState = PlayerState::Idle;
    /** v13: who sat where in the last accounts list (`accounts.json`), for key-named files. Guarded by DirectoryMutex. */
    AccountDirectory Directory;
    /** Guards Directory. */
    std::mutex DirectoryMutex;
    /** Storage suffix the active identity's files were opened with. Guarded by StateMutex. */
    std::string BoundSuffix;
    /** listening.db of the active identity, as opened (GetListeningDbPath). Guarded by HistoryMutex. */
    std::filesystem::path ListeningPath = Paths::GetDataDir() / "listening.db";
    /** A stale-identity check is queued or running (at most one). */
    std::atomic<bool> bIdentityCheckRunning{false};
    /** When the last request-triggered identity check started (Unix seconds); at most one per 10 minutes. */
    std::atomic<std::int64_t> LastIdentityCheckUnix{0};
    /** Serialises SignIn and SignOut around LoginThread. */
    std::mutex LoginMutex;
    std::jthread LoginThread;

    std::unique_ptr<PlaybackController> Controller;
    /** Offline downloads (null without an audio cache). Joined before the cache goes away. */
    std::unique_ptr<OfflineDownloader> Downloads;
    /** SetDownloaded(true) callers waiting for their track (v24). */
    std::mutex DownloadWaitersMutex;
    std::multimap<std::string, Completion<void>> DownloadWaiters;

    /** Answers the SetDownloaded callers whose track is no longer queued or running. */
    void AnswerDownloadWaiters() {
        std::vector<std::pair<Completion<void>, Result<void>>> Ready;
        {
            std::scoped_lock Lock(DownloadWaitersMutex);
            for (auto It = DownloadWaiters.begin(); It != DownloadWaiters.end();) {
                const DownloadItem Item = Downloads->GetItem(It->first);
                if (Item.State == DownloadState::Queued || Item.State == DownloadState::Downloading) {
                    ++It;
                    continue;
                }
                Result<void> Outcome;
                if (Item.State == DownloadState::Failed) {
                    Outcome = MakeError(ErrorCode::NetworkUnavailable, Item.Error);
                } else if (Item.State == DownloadState::None) {
                    Outcome = MakeError(ErrorCode::Cancelled, "the download was cancelled");
                }
                Ready.emplace_back(std::move(It->second), std::move(Outcome));
                It = DownloadWaiters.erase(It);
            }
        }
        for (auto& [Done, Outcome] : Ready) {
            if (Done) {
                Done(std::move(Outcome));
            }
        }
    }

    /** Saves the download queue on the pool (it re-seals the inventory). */
    void SaveDownloadQueue() {
        Pool.Submit([this](std::stop_token) {
            if (Downloads) {
                Downloads->Persist();
            }
        });
    }
    /** v22 sleep timer (ADR-0344). After Controller: destroyed first, its hooks call the controller. */
    std::unique_ptr<SleepTimer> Sleep;

    // --- Network policy (v22, ADR-0342) ---
    /** Serialises ApplyNetworkPolicy (decide, apply, publish) and shutdown. */
    std::mutex PolicyApplyMutex;
    /** Guards PolicySettings and Policy. */
    mutable std::mutex PolicyMutex;
    NetworkPolicySettings PolicySettings;
    /** The decision last applied (nullopt before the first). */
    std::optional<NetworkPolicyDecision> Policy;
    /** Set in ~Engine: no more applies (the controller is going away). Guarded by PolicyApplyMutex. */
    bool bPolicyStopped = false;

    /** The current decision (or what it would be before the first apply). */
    NetworkPolicyDecision CurrentPolicy() const {
        std::scoped_lock Lock(PolicyMutex);
        if (Policy) {
            return *Policy;
        }
        return DecideNetworkPolicy(PolicySettings, NetworkConditions{.Kind = Network ? Network->GetKind() : NetworkKind::Unmetered,
                                                                     .bDataSaver = Network && Network->IsDataSaver()});
    }

    /** Re-decides from the settings and the network; applies and publishes a changed decision. Any thread. */
    void ApplyNetworkPolicy(const bool bSettingsChanged = false) {
        std::scoped_lock Serial(PolicyApplyMutex);
        if (bPolicyStopped || !Network) {
            return;
        }
        const NetworkConditions Conditions{.Kind = Network->GetKind(), .bDataSaver = Network->IsDataSaver()};
        NetworkPolicyDecision Next;
        bool bChanged = false;
        {
            std::scoped_lock Lock(PolicyMutex);
            Next = DecideNetworkPolicy(PolicySettings, Conditions);
            bChanged = bSettingsChanged || !Policy || *Policy != Next;
            Policy = Next;
        }
        if (Native) {
            Native->SetQuality(Next.StreamQuality);
        }
        if (Controller) {
            Controller->SetPrefetchAllowed(Next.bPrefetch);
        }
        if (Downloads) {
            Downloads->SetHeld(!Next.bDownloads);
        }
        if (Scheduler) {
            Scheduler->SetAutomaticAllowed(Next.bBackgroundSync); // v24: Data Saver on mobile data
        }
        if (bChanged) {
            YTM_LOG(LogNet, Info, "Network policy: {}{}, stream {}, prefetch {}, downloads {} ({})", ToString(Next.Kind),
                    Next.bDataSaver ? " + Data Saver" : "", ToString(Next.StreamQuality), Next.bPrefetch ? "on" : "off",
                    Next.bDownloads ? "on" : "waiting", ToString(Next.DownloadQuality));
            Bus.Publish(Events::NetworkPolicyChanged{Next});
        }
    }
    /** The built-in assistant (13.7): its own pool and HttpClient; `<DataDir>/assistant`. */
    // The assistant folder holds the sealed API keys (keys/): never backed up on Android
    // (`no_backup/`, ADR-0259); the same folder as before on desktop, where both roots are one.
    AssistantService AssistantSvc{Paths::GetNoBackupDir() / "assistant"};
    /** Liner Notes stats: StatsService's read-only connection, reopened when the identity's database changes. */
    std::mutex StatsMutex;
    std::unique_ptr<StatsService> LinerStats;
    std::filesystem::path LinerStatsPath;
    // --- The Jam (v6): created on first use; reset first in ~Engine, before the controller stops ---
    /** Guards the three below. */
    std::mutex JamMutex;
    std::unique_ptr<IJamTransport> JamNet;
    std::unique_ptr<EngineJamPlayer> JamPlayer;
    std::unique_ptr<JamClient> Jam;
    /** Profile last handed to the Jam client. */
    std::string JamProfileName;
    // --- Migration and two-way sync (v17, ADR-0191 to ADR-0195): created on first use; reset first in ~Engine ---
    /** Guards the two below. */
    std::mutex MigrationMutex;
    /** The YouTube Music side the service writes through (this Engine's commands). */
    std::unique_ptr<IYtmTarget> MigrationTarget;
    /** The migration service (its own worker; waits on Pool commands, so it goes before Pool). */
    std::unique_ptr<MigrationService> MigrationSvc;
    /** The install key (Jam and Connect share it), loaded on first use. Guarded by JamMutex. */
    std::shared_ptr<const JamIdentity> InstallKey;
    // --- Unrecorded Connect (v18): created on first use; reset in ~Engine with the Jam ---
    std::unique_ptr<EngineConnectPlayer> ConnectPlayer;
    std::unique_ptr<ConnectClient> ConnectSvc;

    /** The install key (caller holds JamMutex). */
    std::shared_ptr<const JamIdentity> InstallIdentity() {
        if (InstallKey) {
            return InstallKey;
        }
        if (Result<JamIdentity> Key = JamIdentity::LoadOrCreate(Paths::GetNoBackupDir() / "jam-key.bin"); Key) {
            InstallKey = std::make_shared<const JamIdentity>(std::move(*Key));
        } else {
            // A key that can't be decrypted is kept on disk (never silently replaced); this
            // session uses a temporary identity instead.
            YTM_LOG(LogJam, Warning, "Jam key unusable ({}); using a temporary identity", Key.error().ToString());
            Result<JamIdentity> Temp = JamIdentity::CreateEphemeral();
            InstallKey = std::make_shared<const JamIdentity>(Temp ? std::move(*Temp) : JamIdentity::FromSeed(Ed25519::Seed{}));
        }
        return InstallKey;
    }
    // Every data member is declared above the pool: members are destroyed in reverse order, and
    // a pool task (ResolveIdentity) reads these two (ADR-0235; EngineLayout test).
    /** The default account key from the options (validated in Create; empty = none). */
    std::string DefaultAccountKey;
    /** The identity settings.json remembered at Create (the startup basis when there is no default). */
    AccountIdentity RememberedIdentity;

    /** Last data member: destroyed first, which joins the pool, so queued work never outlives what it touches. */
    TaskPool Pool{4};

    /** The year's summary for Liner Notes (pool only). Imported history is never part of it (StatsService reads plays only). */
    Result<ListeningSummary> LinerNotesSummary(const std::filesystem::path& DbPath, const int Year) {
        if (Year < 2000 || Year > 2200) {
            return MakeError(ErrorCode::InvalidArgument, "that year is out of range");
        }
        if (CurrentHistory()) {
            CurrentHistory()->Flush(); // plays that just ended are counted
        }
        std::scoped_lock Lock(StatsMutex);
        if (!LinerStats || LinerStatsPath != DbPath) {
            auto Opened = StatsService::Open(DbPath);
            if (!Opened) {
                return std::unexpected(Opened.error());
            }
            LinerStats = std::move(*Opened);
            LinerStatsPath = DbPath;
        }
        return LinerStats->GetSummary(StatsService::RangeForYear(Year));
    }

    /** Runs Work on the pool and hands its result to Done. */
    template <typename T, typename F>
    void Run(Completion<T> Done, F Work) {
        Pool.Submit([Done = std::move(Done), Work = std::move(Work)](std::stop_token Token) mutable {
            Result<T> Outcome = Work(Token);
            if (Done) {
                Done(std::move(Outcome));
            }
        });
    }

    /** The active identity's history recorder, or null (shared: a running import keeps its own). */
    std::shared_ptr<HistoryRecorder> CurrentHistory() {
        std::scoped_lock Lock(HistoryMutex);
        return History;
    }

    /** Where accounts.json lives. */
    static std::filesystem::path DirectoryFile() { return Paths::GetDataDir() / "accounts.json"; }

    /** The storage suffix of Identity's files: by account key once known, else by index (AccountDirectory::StorageSuffix). */
    std::string SuffixOf(const AccountIdentity& Identity) {
        std::scoped_lock Lock(DirectoryMutex);
        return Directory.StorageSuffix(Identity);
    }

    /**
     * The identity's files (the legacy owner keeps the unsuffixed names): library, queue and
     * history in the data folder, the page and detail caches in the (local) cache folder. The one
     * list binding and RemoveAccount share (ADR-0224).
     */
    static AccountFiles FilesOf(const std::string& Suffix) {
        return AccountFiles::For(Suffix, Paths::GetDataDir(), Paths::GetCacheDir());
    }

    /**
     * ADR-0213: a stored artwork URL can stay in a page cache while its picture can still be
     * served: a signed i.ytimg.com URL only while the thumbnail cache holds it (its signature may
     * expire), any other host always (the size is rewritten per request).
     */
    ArtworkIdentity::UsableFn StoredArtUsable() {
        return [this](const std::string& Url) { return !ArtworkIdentity::IsSigned(Url) || Thumbnails.Holds(Url, 0); };
    }

    /** Milliseconds since the Unix epoch (a cache stamp). */
    static std::int64_t NowEpochMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    /** Runs a shelf-page fetch and keeps its result in the page cache under Key (first pages only). */
    void BrowseCached(std::string Key, Completion<ShelfPage> Done, std::function<Result<ShelfPage>(const std::stop_token&)> Fetch) {
        const std::uint64_t Epoch = Pages.GetEpoch(); // a switch while this runs drops the result from the cache
        Run<ShelfPage>(std::move(Done), [this, Key = std::move(Key), Fetch = std::move(Fetch), Epoch](const std::stop_token& T) {
            Result<ShelfPage> Page = Fetch(T);
            if (Page) {
                const std::int64_t NowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                // An identical refresh is stored identically (ADR-0213): the next start shows
                // artwork already in the thumbnail cache, with no download.
                if (const std::optional<CachedShelfPage> Before = Pages.Get(Key)) {
                    ShelfPage Stored = *Page;
                    ArtworkIdentity::KeepShown(Before->Page, Stored, StoredArtUsable());
                    (void)Pages.Put(Key, Stored, NowMs, Epoch);
                } else {
                    (void)Pages.Put(Key, *Page, NowMs, Epoch);
                }
            }
            return Page;
        });
    }

    /**
     * Takes a fresh accounts list into the directory and saves accounts.json if anything changed.
     * @return The directory as it was before (who was where last time), for ChooseStartIdentity.
     */
    AccountDirectory LearnAccounts(std::vector<AccountListEntry>& List) {
        std::scoped_lock Lock(DirectoryMutex);
        AccountDirectory Before = Directory;
        if (Directory.Update(List)) {
            if (Result<void> Saved = Directory.Save(DirectoryFile()); !Saved) {
                YTM_LOG(LogAuth, Warning, "accounts.json not saved: {}", Saved.error().ToString());
            }
        }
        for (AccountListEntry& E : List) {
            E.bRemoved = Directory.IsRemoved(E.AccountKey); // v16
        }
        return Before;
    }

    /** v16: the rows the engine may act as (not removed by the user). */
    static std::vector<AccountListEntry> Usable(const std::vector<AccountListEntry>& List) {
        std::vector<AccountListEntry> Out;
        for (const AccountListEntry& E : List) {
            if (!E.bRemoved) {
                Out.push_back(E);
            }
        }
        return Out;
    }

    /** Opens the listening history at File (a missing or broken one leaves history off, as at startup). */
    void OpenHistory(const std::filesystem::path& File) {
        {
            std::scoped_lock Lock(HistoryMutex);
            History.reset(); // closes the previous identity's database first (its writer thread flushes)
            ListeningPath = File;
        }
        auto Opened = HistoryRecorder::Open(File, EngineVersion);
        if (!Opened) {
            YTM_LOG(LogCore, Warning, "Listening history unavailable: {}", Opened.error().ToString());
            return;
        }
        std::scoped_lock Lock(HistoryMutex);
        History = std::shared_ptr<HistoryRecorder>(std::move(*Opened));
    }

    /**
     * Moves every per-identity piece of state to Target (1.7.3). Blocking: pool only, with
     * IdentityMutex held. Shared state (audio, thumbnail and lyrics caches, lyrics nudges,
     * offline pins) is untouched.
     */
    void ApplyIdentity(const AccountIdentity& Target) {
        // 1. Finish everything that belongs to the old identity: the play (its history row and
        //    playback report are the old account's), pending reports, the queue file.
        Controller->Stop();
        Controller->WaitIdle();
        Reporter.Flush();
        SaveQueue();

        // 2. Requests act as the new identity from here on (the ytcfg is re-read for its AuthUser).
        InnerTube.SetIdentity(Target);

        // 3. Its own library, history and queue (named by account key once known, v13).
        //    Refreshes queued for the old identity are dropped.
        const std::string Suffix = SuffixOf(Target);
        const AccountFiles Files = FilesOf(Suffix);
        Scheduler->DropPendingRefreshes();
        Library.Rebind(Files.Metadata);
        Pages.Rebind(Files.Pages); // v14: its own pages; the previous identity's are gone from memory
        Details.Rebind(Files.Details); // v19: its own albums and artists, likewise
        if (Result<void> Loaded = Library.LoadFromDisk(); !Loaded && Loaded.error().Code != ErrorCode::NotFound) {
            YTM_LOG(LogLibrary, Warning, "Library warm start skipped after the account switch: {}", Loaded.error().ToString());
        }
        OnLibrary(Library.GetLibrary());
        OpenHistory(Files.Listening);
        // ADR-0225: a SaveQueue already running on the pool (a pause just before the switch)
        // must not take the old queue and then write it to the new file: the file, the queue
        // and its resume point change together, between two saves.
        QueueFile.Rebind(Files.Queue, [this, &Suffix](const std::filesystem::path& File) {
            {
                std::scoped_lock Lock(StateMutex);
                BoundSuffix = Suffix;
            }
            Queue.SetQueue({}, 0, QueueContext{});
            LoadQueue(File);
        });
        CueRestored(); // v16: its last song shows in the player, paused where it was
        const std::uint64_t Revision = Queue.GetRevision();
        LastQueueRevision.store(Revision);
        Bus.Publish(Events::QueueChanged{Revision});
        YTM_LOG(LogAuth, Info, "Acting as identity {} (AuthUser {}, brand: {})", Suffix.empty() ? std::string("legacy files") : Suffix.substr(1), Target.AuthUser,
                Target.IsBrand());
    }

    /** ApplyIdentity, then the account, the backend decision and IdentityChanged. Caller holds IdentityMutex. */
    void SwitchIdentityLocked(const AccountIdentity& Target, const bool bDegraded, std::string Reason, const std::stop_token& Token) {
        ApplyIdentity(Target);
        Bus.Publish(Events::IdentityChanged{Target, bDegraded, std::move(Reason)});
        DecideBackend(Token);
        // The identity's library is its own (often still empty): sync it now, in the background.
        Scheduler->RequestFullSync(SyncTrigger::AccountSwitch);
    }

    /** Track metadata for an optimistic library edit: the library first, then the play queue. */
    std::optional<Track> LookupTrack(const std::string& VideoId) {
        if (std::optional<Track> Known = LibraryEdits::FindTrack(*Library.GetLibrary(), VideoId)) {
            return Known;
        }
        for (const QueueItem& Item : Queue.GetItems()) {
            if (Item.Song.VideoId == VideoId) {
                return Item.Song;
            }
        }
        return std::nullopt;
    }

    /**
     * A mutation, kept consistent with the local library (ADR-0171): LocalEdit runs on a copy of
     * the snapshot first (the library updates at once); if Send fails, the touched Targets are
     * restored from the snapshot taken before; if it succeeds, they are re-fetched (debounced)
     * so the local copy follows the server. Blocking: pool only.
     */
    template <typename T>
    Result<T> Mutate(const std::vector<LibraryTarget>& Targets, const std::function<bool(LibrarySnapshot&)>& LocalEdit, const std::function<Result<T>()>& Send) {
        const std::uint64_t Epoch = Library.GetEpoch();
        const std::shared_ptr<const LibrarySnapshot> Before = Library.GetLibrary();
        bool bEdited = false;
        if (LocalEdit) {
            Result<bool> Applied = Library.Update(LocalEdit, Epoch);
            bEdited = Applied && *Applied;
            if (!Applied) {
                YTM_LOG(LogLibrary, Warning, "Local library edit skipped: {}", Applied.error().ToString());
            }
        }
        Result<T> Sent = Send();
        if (!Sent) {
            if (bEdited) {
                (void)Library.Update([&Before, &Targets](LibrarySnapshot& Now) {
                    bool bRestored = false;
                    for (const LibraryTarget& Target : Targets) {
                        bRestored = LibraryEdits::Restore(Now, *Before, Target) || bRestored;
                    }
                    return bRestored;
                }, Epoch);
            }
            return Sent;
        }
        if (Library.GetEpoch() == Epoch) {
            Scheduler->NoteLocalChange(Targets); // the old identity's edits are not re-fetched as the new one
        }
        return Sent;
    }

    /** Why ResolveIdentity runs. */
    enum class ResolveCause {
        /** Background startup: the default account, else the remembered identity (followed by key). */
        Startup,
        /** A new session was stored: its first account, with its files named by key. */
        SignIn,
        /** A 401/403 as a non-default identity: is it still in the session? */
        Rejected,
    };

    /**
     * Matches the identity against a fresh accounts list (one rate-limited request), records the
     * list in accounts.json, and switches as a whole when the chosen identity or its files differ
     * from what is bound (AccountDirectory::ChooseStartIdentity). A failed list request changes
     * nothing (offline start keeps the cached mapping).
     * @return True if it switched (DecideBackend already ran).
     */
    bool ResolveIdentity(const ResolveCause Cause, const std::stop_token& Token) {
        std::scoped_lock Lock(IdentityMutex);
        const AccountIdentity Active = InnerTube.GetIdentity();
        if (!InnerTube.HasSession() || (Cause == ResolveCause::Rejected && Active.IsDefault())) {
            return false; // a 401/403 as the session's own first account is not a stale identity
        }
        AccountManager Accounts(InnerTube);
        Result<std::vector<AccountListEntry>> List = Accounts.FetchAccountsList(Token);
        if (!List) {
            YTM_LOG(LogAuth, Warning, "Could not check the active account ({}); keeping it", List.error().ToString());
            return false;
        }
        const AccountDirectory Before = LearnAccounts(*List);
        const AccountIdentity Basis = Cause == ResolveCause::Startup ? RememberedIdentity : Cause == ResolveCause::SignIn ? AccountIdentity{} : Active;
        const std::string DefaultKey = Cause == ResolveCause::Startup ? DefaultAccountKey : std::string();
        const std::vector<AccountListEntry> Allowed = Usable(*List); // v16: never open a removed account
        StartIdentityChoice Choice = AccountDirectory::ChooseStartIdentity(DefaultKey, Basis, Before, Allowed);
        if (const auto Chosen = std::ranges::find_if(*List, [&Choice](const AccountListEntry& E) { return E.Identity == Choice.Target; });
            Chosen != List->end() && Chosen->bRemoved) {
            // The fallback rule landed on the session's first account, which the user removed: use the first one left.
            const auto First = std::ranges::find_if(Allowed, [](const AccountListEntry& E) { return !E.bDisabled; });
            if (First != Allowed.end()) {
                Choice.Target = First->Identity;
                Choice.Why = StartIdentityChoice::Rule::Fallback;
            }
        }

        const std::string TargetSuffix = SuffixOf(Choice.Target);
        std::string Bound;
        {
            std::scoped_lock StateLock(StateMutex);
            Bound = BoundSuffix;
        }
        const bool bSwitch = Choice.Target != Active || TargetSuffix != Bound;
        if (bSwitch) {
            std::string Reason;
            if (Choice.bDegraded) {
                Reason = !Basis.IsBrand()                                     ? "That Google account is no longer signed in; switched to your first account."
                         : Choice.Target.IsDefault() && Basis.AuthUser != 0 ? "The brand account is no longer available; switched to your first account."
                                                                              : "The brand account is no longer available; switched to its Google account.";
                YTM_LOG(LogAuth, Warning, "Remembered identity is not in the session's accounts list; falling back (brand: {})", Basis.IsBrand());
            } else {
                YTM_LOG(LogAuth, Info, "Opening the {} (AuthUser {} -> {}, files {})",
                        Choice.Why == StartIdentityChoice::Rule::Default      ? "default account"
                        : Choice.Why == StartIdentityChoice::Rule::Reanchored ? "remembered account at its new index"
                                                                              : "remembered account",
                        Active.AuthUser, Choice.Target.AuthUser, TargetSuffix == Bound ? "unchanged" : "rebound by account key");
            }
            SwitchIdentityLocked(Choice.Target, Choice.bDegraded, std::move(Reason), Token);
        }
        if (Cause == ResolveCause::Startup && Choice.bDefaultMissing) {
            const auto Opened = std::ranges::find_if(*List, [&Choice](const AccountListEntry& E) { return E.Identity == Choice.Target; });
            YTM_LOG(LogAuth, Info, "The default account is not signed in to this session; opened another");
            Bus.Publish(Events::DefaultAccountUnavailable{Opened == List->end() ? std::string() : Opened->Name});
        }
        return bSwitch;
    }

    /** InnerTube saw a 401/403 as a non-default identity: re-check it on the pool (at most once per 10 minutes). */
    void OnIdentityRejected() {
        const std::int64_t Now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        if (Now - LastIdentityCheckUnix.load() < 600 || bIdentityCheckRunning.exchange(true)) {
            return;
        }
        LastIdentityCheckUnix.store(Now);
        Pool.Submit([this](std::stop_token Token) {
            (void)ResolveIdentity(ResolveCause::Rejected, Token);
            bIdentityCheckRunning.store(false);
        });
    }

    /** Forgets who sat where (a new or no session: its AuthUser indices may mean other people). The legacy owner stays: it describes files on disk. */
    void ForgetAccounts() {
        std::scoped_lock Lock(DirectoryMutex);
        if (Directory.GetKnown().empty()) {
            return;
        }
        Directory.ForgetKnown();
        if (Result<void> Saved = Directory.Save(DirectoryFile()); !Saved) {
            YTM_LOG(LogAuth, Warning, "accounts.json not saved: {}", Saved.error().ToString());
        }
    }

    /** Back to the default identity (new session or sign-out): AuthUser indices of another session mean other people. */
    void ResetIdentity(const std::stop_token& Token, const bool bThenDecide) {
        std::scoped_lock Lock(IdentityMutex);
        std::string Bound;
        {
            std::scoped_lock StateLock(StateMutex);
            Bound = BoundSuffix;
        }
        if (InnerTube.GetIdentity().IsDefault() && SuffixOf(AccountIdentity{}) == Bound) {
            if (bThenDecide) {
                DecideBackend(Token);
            }
            return;
        }
        ApplyIdentity(AccountIdentity{});
        Bus.Publish(Events::IdentityChanged{AccountIdentity{}, false, {}});
        if (bThenDecide) {
            DecideBackend(Token);
        }
    }

    IPlaybackBackend* GetFallback() {
        if (!Options.bAllowFallback) {
            return nullptr;
        }
        std::scoped_lock Lock(FallbackMutex);
        if (bFallbackBlocked) {
            return nullptr; // sign-out is wiping the profile
        }
        if (!Fallback) {
            auto Created = std::make_unique<FallbackBackend>(FallbackOptions{.ProfileDirectory = Paths::GetLocalDir() / "webview2-login"});
            if (Result<void> Started = Created->Start(); !Started) {
                YTM_LOG(LogFallback, Error, "Fallback player unavailable: {}", Started.error().ToString());
                return nullptr;
            }
            Fallback = std::move(Created);
        }
        return Fallback.get();
    }

    void OnLibrary(std::shared_ptr<const LibrarySnapshot> Snapshot) {
        auto Rebuilt = std::make_shared<SearchEngine>(Snapshot->Playlists);
        {
            std::scoped_lock Lock(StateMutex);
            SearchSnapshot = Snapshot;
            Search = std::move(Rebuilt);
        }
        Bus.Publish(Events::LibraryUpdated{std::move(Snapshot)});
    }

    void OnInstance(const PlaybackInstanceEvent& E) {
        if (const std::shared_ptr<HistoryRecorder> Recorder = CurrentHistory()) {
            switch (E.Type) {
                case PlaybackInstanceEvent::Kind::Started:
                    if (E.Item) {
                        Recorder->OnInstanceStarted(E.InstanceId, E.Item->Song,
                                                   PlayContext{.Source = E.Item->Source.empty() ? "context" : E.Item->Source,
                                                               .bOffline = !Network->IsOnline(),
                                                               .ClockSource = E.Source == "fallback" ? "fallback-estimated" : "native"});
                    }
                    break;
                case PlaybackInstanceEvent::Kind::Progress:
                    Recorder->OnProgress(E.InstanceId, E.DeltaMs);
                    break;
                case PlaybackInstanceEvent::Kind::Ended:
                    Recorder->OnEnded(E.InstanceId, ToHistoryReason(E.Reason));
                    break;
                case PlaybackInstanceEvent::Kind::Paused:
                case PlaybackInstanceEvent::Kind::Resumed:
                case PlaybackInstanceEvent::Kind::Seeked:
                    break; // the recorder counts rendered time only, which Progress carries
            }
        }
        Bus.Publish(Events::PlaybackInstance{E});
    }

    /** Reads the account, then decides the backend (3.7). Blocking: pool only. */
    void DecideBackend(const std::stop_token& Token) {
        BackendInputs Inputs{.bSignedIn = InnerTube.HasSession()};
        if (Inputs.bSignedIn) {
            AccountManager Accounts(InnerTube);
            if (Result<AccountInfo> Info = Accounts.FetchAccount(Token); Info) {
                Inputs.bPremium = Info->bIsPremium;
                {
                    std::scoped_lock Lock(StateMutex);
                    Account = *Info;
                }
                Bus.Publish(Events::AccountChanged{true, *Info});
            } else {
                YTM_LOG(LogAuth, Warning, "Could not read the account: {}", Info.error().ToString());
                Bus.Publish(Events::AccountChanged{true, {}});
            }
        } else {
            {
                std::scoped_lock Lock(StateMutex);
                Account.reset();
            }
            Bus.Publish(Events::AccountChanged{false, {}});
        }
        if (Options.bRunCanary && ChooseBackend(Inputs).Choice == BackendChoice::Native) {
            if (Result<CanaryReport> Canary = RunStreamCanary(Resolver, Http); !Canary) {
                Inputs.CanaryError = Canary.error();
            }
        }
        BackendDecision Chosen = ChooseBackend(Inputs);
        if (!Options.bAllowFallback && Chosen.Choice == BackendChoice::Fallback) {
            Chosen = {BackendChoice::Native, "fallback disabled by options", false};
        }
        YTM_LOG(LogCore, Info, "Backend: {} ({})", Chosen.Choice == BackendChoice::Native ? "native" : "fallback", Chosen.Reason);
        {
            std::scoped_lock Lock(StateMutex);
            Decision = Chosen;
        }
        Controller->SetBackendChoice(Chosen.Choice);
        Bus.Publish(Events::BackendChanged{Chosen});
    }

    /**
     * Restores queue.json. A malformed or type-confused file (M6: a string where an array was
     * expected used to throw out of nlohmann and kill startup) is moved to `queue.json.corrupt`
     * and the app starts with an empty queue, as Settings does. File is the bound queue file
     * (called inside QueueFile.Rebind, so no save runs meanwhile).
     */
    void LoadQueue(const std::filesystem::path& File) {
        {
            std::scoped_lock Lock(StateMutex);
            ResumeVideoId.clear();
            ResumeMs = 0;
        }
        std::error_code Ec;
        constexpr std::uintmax_t MaxQueueBytes = 16ull * 1024 * 1024;
        const std::uintmax_t Size = std::filesystem::file_size(File, Ec);
        if (Ec) {
            return; // no saved queue
        }
        Result<void> Loaded = MakeError(ErrorCode::InvalidArgument, "queue.json too large");
        if (Size <= MaxQueueBytes) {
            std::ifstream In(File, std::ios::binary);
            const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
            Result<nlohmann::json> Saved = ParseJson(Text, JsonLimits{.MaxDepth = 64, .MaxBytes = MaxQueueBytes});
            Loaded = Saved ? Queue.FromJson(*Saved) : Result<void>(std::unexpected(Saved.error()));
            if (Loaded) {
                ReadResume(*Saved);
            }
        }
        if (Loaded) {
            return;
        }
        std::filesystem::path Quarantine = File;
        Quarantine += ".corrupt";
        if (Result<void> Moved = SafeFs::Rename(File, Quarantine, true); !Moved) { // link-safe (M0-10)
            YTM_LOG(LogQueue, Warning, "Couldn't quarantine queue.json: {}", Moved.error().ToString());
        }
        YTM_LOG(LogQueue, Error, "Saved queue was unreadable ({}); moved to {} and starting empty", Loaded.error().ToString(), FsNoThrow::ToUtf8(Quarantine.filename()));
    }

    /** v16: reads queue.json's "resume" point (validated: an 11-character video id, a position of 0 to 24 h). */
    void ReadResume(const nlohmann::json& Saved) {
        const auto Resume = Saved.find("resume");
        if (Resume == Saved.end() || !Resume->is_object()) {
            return;
        }
        const auto Id = Resume->find("video_id");
        const auto Ms = Resume->find("position_ms");
        if (Id == Resume->end() || !Id->is_string() || Ms == Resume->end() || !Ms->is_number_integer()) {
            return;
        }
        std::string VideoId = Id->get<std::string>();
        const std::int64_t Position = Ms->get<std::int64_t>();
        if (VideoId.size() != 11 || Position < 0 || Position > 24LL * 3600 * 1000) {
            return;
        }
        std::scoped_lock Lock(StateMutex);
        ResumeVideoId = std::move(VideoId);
        ResumeMs = Position;
    }

    /**
     * v16: shows the queue's current song in the player, paused where it was last time
     * (PlaybackController::Cue: nothing is loaded or reported until the user presses play).
     * A song that had nearly ended starts from the top.
     */
    void CueRestored() {
        const std::optional<QueueItem> Item = Queue.GetCurrent();
        if (!Item || !Controller) {
            return;
        }
        std::int64_t Position = 0;
        {
            std::scoped_lock Lock(StateMutex);
            if (Item->Song.VideoId == ResumeVideoId) {
                Position = ResumeMs;
            }
        }
        const std::int64_t LengthMs = static_cast<std::int64_t>(Item->Song.DurationSeconds) * 1000;
        if (LengthMs > 0 && Position > LengthMs - 3000) {
            Position = 0;
        }
        Controller->Cue(std::chrono::milliseconds{Position});
    }

    /** Writes the queue and its resume point to the bound queue file (never across a switch, ADR-0225). */
    void SaveQueue() {
        const Result<void> Written = QueueFile.Write([this] {
            nlohmann::json Saved = Queue.ToJson();
            const std::optional<QueueItem> Item = Queue.GetCurrent();
            std::scoped_lock Lock(StateMutex);
            if (Item && !ResumeVideoId.empty() && Item->Song.VideoId == ResumeVideoId) {
                Saved["resume"] = {{"video_id", ResumeVideoId}, {"position_ms", ResumeMs}}; // v16
            }
            return Saved.dump();
        });
        if (!Written) {
            YTM_LOG(LogQueue, Warning, "Queue not saved: {}", Written.error().ToString());
        }
    }
};

Engine::Engine() : Pimpl(std::make_unique<Impl>()) {}

Engine::~Engine() {
    if (Pimpl->Host) {
        Pimpl->Host->SetNetworkListener({}); // returns once no host callback still runs against Network
    }
    if (Pimpl->Network) {
        Pimpl->Network->SetConditionsCallback({});
    }
    {
        std::scoped_lock Lock(Pimpl->PolicyApplyMutex); // waits out an apply in flight (the desktop poller's thread)
        Pimpl->bPolicyStopped = true;
    }
    if (Pimpl->Controller) {
        Pimpl->Controller->SetStoppedAfterTrackCallback({});
    }
    Pimpl->Sleep.reset(); // joins the timer thread; its hooks use the controller
    struct ClearHost {
        std::shared_ptr<IAndroidHost> Host;
        ~ClearHost() {
            // Last, after everything that may still seal a secret (queue, history, reporter flush).
            if (Host && KeystoreEnvelope::GetProcessHost() == Host) {
                KeystoreEnvelope::SetProcessHost(nullptr);
                PlatformNetConfig::Reset();
                SystemProxy::SetHost(std::nullopt);
            }
        }
    } ClearAtEnd{Pimpl->Host};
    {
        std::scoped_lock Lock(Pimpl->MigrationMutex);
        Pimpl->MigrationSvc.reset(); // joins the migration worker while the pool can still finish its commands
        Pimpl->MigrationTarget.reset();
    }
    if (Pimpl->Scheduler) {
        Pimpl->Scheduler->Stop(); // a running sync stops at its next request
    }
    {
        std::scoped_lock Lock(Pimpl->JamMutex);
        Pimpl->Jam.reset(); // leaves the room and joins its threads while the controller still runs
        Pimpl->ConnectSvc.reset(); // says goodbye to the group, same reason
    }
    if (Pimpl->Controller) {
        Pimpl->Controller->Stop();
        Pimpl->Controller->WaitIdle();
    }
    if (Pimpl->Native) {
        // The audio callback stops copying into the tap before the device goes. The analyzer only
        // runs on GetAudioSpectrum callers, which the UI has stopped by now; it holds no
        // reference to the tap, so member order (Analyzer before Native) is safe either way.
        Pimpl->Native->GetPlayer().GetAudioTap().SetEnabled(false);
    }
    if (Pimpl->Downloads) {
        Pimpl->Downloads->Stop();    // joins the download worker; its callbacks still find Downloads
        Pimpl->Downloads->Persist(); // a queue change the pool didn't get to save
    }
    Pimpl->Downloads.reset();
    Pimpl->SaveQueue();
    Pimpl->Reporter.Flush();
}

Result<std::unique_ptr<Engine>> Engine::Create(const EngineOptions& Options, std::shared_ptr<IAndroidHost> Host) {
    if (Result<void> Init = Paths::Initialise(); !Init) {
        return std::unexpected(Init.error());
    }
    std::unique_ptr<Engine> Self(new Engine());
    Impl& I = *Self->Pimpl;
    I.Options = Options;
    I.PolicySettings = NetworkPolicySettings{.UnmeteredQuality = Options.Quality,
                                             .MeteredQuality = Options.MeteredQuality,
                                             .bMeteredPrefetch = Options.bMeteredPrefetch,
                                             .bDownloadsUnmeteredOnly = Options.bDownloadsUnmeteredOnly,
                                             .DownloadQuality = Options.DownloadQuality};
    // v21 (ADR-0251): with a platform host, online/offline comes from its network callback.
    if (Host) {
        // Secrets first (ADR-0287): CredentialStore and the cache key below open UNRA envelopes
        // through this host's Keystore.
        KeystoreEnvelope::SetProcessHost(Host);
        // Trust anchors (ADR-0288) and the proxy before the first request.
        ApplyHostNetConfig(*Host);
        const HostNetworkState Now = Host->CurrentNetwork();
        I.Network = std::make_unique<NetworkMonitor>(NetworkMonitor::HostDriven{}, Now.bOnline);
        I.Network->SetHostState(Now.bOnline, Now.bUnmetered, Now.bDataSaver);
        I.Host = std::move(Host);
        I.Sandbox.SetPlatformHost(I.Host); // Android: the player JS runs in the isolated JsBoxService (ADR-0338)
        I.Host->SetNetworkListener([Net = I.Network.get(), Platform = I.Host.get()](const HostNetworkState& State) {
            // A network change can bring a new per-network proxy (SystemProxy.h).
            SystemProxy::SetHost(Platform->DefaultProxy());
            Net->SetHostState(State.bOnline, State.bUnmetered, State.bDataSaver);
        });
    } else {
        I.Network = std::make_unique<NetworkMonitor>();
    }
    I.LyricsLrclib.SetEnabled(Options.bLyricsLrclib);

    if (Result<CookieJar> Jar = I.Credentials.Load(); Jar) {
        I.InnerTube.SetCookies(std::move(*Jar));
    } else if (Jar.error().Code != ErrorCode::NotSignedIn) {
        YTM_LOG(LogAuth, Warning, "Stored session unusable: {}", Jar.error().ToString());
    }
    // v7: the stored identity (settings.json is hand-editable: validate). Startup re-checks it against the session.
    if (Result<AccountIdentity> Chosen = AccountIdentity::Make(Options.AuthUser, Options.PageId); Chosen) {
        I.RememberedIdentity = std::move(*Chosen);
    } else {
        YTM_LOG(LogAuth, Warning, "Stored account choice is invalid ({}); using the first account", Chosen.error().Message);
    }
    // v13: the default account, and who sat where last time (accounts.json, hand-editable: validated).
    if (AccountDirectory::IsValidKey(Options.DefaultAccountKey)) {
        I.DefaultAccountKey = Options.DefaultAccountKey;
    } else if (!Options.DefaultAccountKey.empty()) {
        YTM_LOG(LogAuth, Warning, "Stored default account is not a valid account key; ignoring it");
    }
    I.Directory = AccountDirectory::Load(Impl::DirectoryFile());
    // Warm start as the default account where it was last seen (offline starts open it too);
    // the startup resolution corrects this once the accounts list arrives.
    AccountIdentity StartIdentity = I.RememberedIdentity;
    if (!I.DefaultAccountKey.empty()) {
        if (const std::optional<AccountIdentity> Seen = I.Directory.IdentityOf(I.DefaultAccountKey)) {
            StartIdentity = *Seen;
        }
    }
    I.BoundSuffix = I.Directory.StorageSuffix(StartIdentity);
    I.InnerTube.SetIdentity(StartIdentity);
    I.InnerTube.SetIdentityRejectedCallback([&I](const AccountIdentity&, ErrorCode) { I.OnIdentityRejected(); });
    const AccountFiles StartFiles = Impl::FilesOf(I.BoundSuffix);
    I.Library.Rebind(StartFiles.Metadata);
    // v14: the page cache is read on a worker, first thing; a GetCachedPage that comes before
    // it is done waits for it (bounded by PageCache::MaxFileBytes; timing in docs/PERFORMANCE.md).
    const std::uint64_t PagesEpoch = I.Pages.BeginRebind(StartFiles.Pages);
    const std::uint64_t DetailsEpoch = I.Details.BeginRebind(StartFiles.Details); // v19, read after the pages
    if (auto Cache = AudioCacheManager::Create(Paths::GetAudioCacheDir(), Paths::GetNoBackupDir() / "audio_cache_key.bin", Options.AudioCacheBytes); Cache) {
        I.AudioCache = std::move(*Cache);
    } else {
        YTM_LOG(LogCache, Warning, "Audio cache unavailable: {}", Cache.error().ToString());
    }
    I.OpenHistory(StartFiles.Listening);
    I.QueueFile.Rebind(StartFiles.Queue, [&I](const std::filesystem::path& File) { I.LoadQueue(File); });

    I.Native = std::make_unique<NativeBackend>(
        I.Resolver, I.Http, PlayerOptions{.bNullOutput = Options.bNullAudio, .DeviceId = Options.OutputDeviceId, .bExclusive = Options.bExclusiveAudio, .OutputGate = Options.OutputGate},
        Options.Quality);
    I.Native->SetNormalization(Options.bNormalizeLoudness);
    I.Native->GetPlayer().SetCrossfade(std::chrono::seconds{std::clamp(Options.CrossfadeSeconds, 0, 12)});
    const bool bSignedIn = I.InnerTube.HasSession();
    I.Decision = bSignedIn || !Options.bAllowFallback ? BackendDecision{BackendChoice::Native, "starting", false}
                                                      : BackendDecision{BackendChoice::Fallback, "signed out", false};
    I.Controller = std::make_unique<PlaybackController>(
        I.Queue, PlaybackController::Dependencies{
                     .Native = I.Native.get(),
                     .GetFallback = [&I] { return I.GetFallback(); },
                     .Choice = I.Decision.Choice,
                     .Cache = I.AudioCache.get(),
                     .Reporter = &I.Reporter,
                     .FetchTracking = [&I](const std::string& Id) -> Result<PlaybackTracking> {
                         if (!I.InnerTube.HasSession()) {
                             return MakeError(ErrorCode::NotSignedIn, "plays are only reported signed in");
                         }
                         return I.Resolver.FetchTracking(Id);
                     },
                     .IsOnline = [&I] { return I.Network->IsOnline(); },
                     // No prefetch signed out: streams are cut off after ~1 min (ADR-0017).
                     .Download = [&I](const std::string& Id, const std::stop_token& Token) -> Result<DownloadedTrack> {
                         if (!I.InnerTube.HasSession()) {
                             return MakeError(ErrorCode::NotSignedIn, "prefetch needs a signed-in session");
                         }
                         // v22: prefetched copies get the quality a stream would on this network.
                         return DownloadStream(I.Resolver, I.Http, Id, Token, I.CurrentPolicy().StreamQuality);
                     },
                     .OnInstance = [&I](const PlaybackInstanceEvent& E) { I.OnInstance(E); },
                 });
    // Gapless / crossfade (ADR-0247): the controller pre-loads the next track; the player mixes.
    I.Controller->SetCrossfade(std::chrono::seconds{std::clamp(Options.CrossfadeSeconds, 0, 12)});
    I.Controller->SetGapless(Options.bGapless);
    if (I.AudioCache) {
        I.Downloads = std::make_unique<OfflineDownloader>(
            *I.AudioCache,
            [&I](const std::string& Id, const std::stop_token& Token) -> Result<DownloadSource> {
                if (I.Options.DownloadOpener) {
                    return I.Options.DownloadOpener(Id, Token);
                }
                if (!I.InnerTube.HasSession()) {
                    return MakeError(ErrorCode::NotSignedIn, "downloads need a signed-in session"); // ADR-0017: signed-out streams stop after a minute
                }
                return OpenDownloadSource(I.Resolver, I.Http, Id, I.CurrentPolicy().DownloadQuality);
            },
            OfflineDownloader::Callbacks{.OnProgress = [&I](const DownloadProgress& P) { I.Bus.Publish(Events::DownloadProgressChanged{P}); },
                                         .OnItem =
                                             [&I](const std::optional<DownloadItem>& Item) {
                                                 I.Bus.Publish(Events::DownloadItemChanged{Item});
                                                 if (!Item || (Item->State != DownloadState::Downloading && Item->State != DownloadState::Queued)) {
                                                     I.AnswerDownloadWaiters();
                                                 }
                                             }},
            // Held until ApplyNetworkPolicy below decides: a queue from the last run must not start on mobile data.
            OfflineDownloader::Options{.bHeld = true, .bSuspended = Options.bDownloadsSuspended});
    }
    // v22 sleep timer (ADR-0344): the fade is the controller's sleep gain; end of track is its stop-after-track.
    I.Sleep = std::make_unique<SleepTimer>(SleepTimer::Hooks{
        .Now = {},
        .TrackRemaining = [&I]() -> std::optional<std::chrono::milliseconds> {
            const PlaybackSnapshot S = I.Controller->GetSnapshot();
            if (!S.Current || S.Duration.count() <= 0 || (S.State != PlayerState::Playing && S.State != PlayerState::Paused)) {
                return std::nullopt;
            }
            return std::max(std::chrono::milliseconds{0}, S.Duration - I.Controller->GetLivePosition());
        },
        .SetGain = [&I](const float Gain) { I.Controller->SetSleepGain(Gain); },
        .Pause = [&I] { I.Controller->SetPaused(true); },
        .SetStopAfterTrack = [&I](const bool bEnabled) { I.Controller->SetStopAfterTrack(bEnabled); },
        .OnChanged = [&I](const SleepTimerState& State, const bool bEnded) { I.Bus.Publish(Events::SleepTimerChanged{State, bEnded}); },
    });
    I.Controller->SetStoppedAfterTrackCallback([&I] {
        if (I.Sleep) {
            I.Sleep->OnStoppedAfterTrack();
        }
    });
    I.Controller->SetChangeCallback([&I](const PlaybackSnapshot& S) {
        I.Bus.Publish(Events::PlaybackChanged{S});
        // v16: remember the song and position, so the next start shows it where it was. Saved at
        // once on a pause or a song change, otherwise at most every 15 s while playing.
        if (S.Current && (S.State == PlayerState::Playing || S.State == PlayerState::Paused)) {
            bool bSave = false;
            {
                std::scoped_lock Lock(I.StateMutex);
                const auto Now = std::chrono::steady_clock::now();
                const bool bNewSong = I.ResumeVideoId != S.Current->Song.VideoId;
                if (bNewSong || S.State != I.LastResumeState || Now - I.LastResumeSave > std::chrono::seconds(15)) {
                    I.LastResumeSave = Now;
                    bSave = true;
                }
                I.ResumeVideoId = S.Current->Song.VideoId;
                I.ResumeMs = S.Position.count();
                I.LastResumeState = S.State;
            }
            if (bSave) {
                I.Pool.Submit([&I](const std::stop_token&) { I.SaveQueue(); });
            }
        }
        if (const std::uint64_t Revision = I.Queue.GetRevision(); I.LastQueueRevision.exchange(Revision) != Revision) {
            I.Bus.Publish(Events::QueueChanged{Revision});
        }
    });
    I.Network->SetChangeCallback([&I](bool bOnline) { I.Bus.Publish(Events::NetworkChanged{bOnline}); });
    // v22 (ADR-0342): quality, prefetch and downloads follow the network kind and Data Saver.
    I.Network->SetConditionsCallback([&I] { I.ApplyNetworkPolicy(); });
    I.ApplyNetworkPolicy();
    I.CueRestored(); // v16: the last song shows in the player, paused where it was (nothing loads until play)
    I.Library.SetUpdatedCallback([&I](std::shared_ptr<const LibrarySnapshot> Snapshot) { I.OnLibrary(std::move(Snapshot)); });
    auto Scheduler = std::make_unique<LibrarySyncScheduler>(
        I.Sync, LibrarySyncScheduler::Hooks{
                    .HasSession = [&I] { return I.InnerTube.HasSession(); },
                    .Now = {},
                    .OnProgress = [&I](const SyncTrigger Trigger, const SyncProgress& P) {
                        I.Bus.Publish(Events::LibrarySyncProgress{.Stage = P.Stage, .Done = P.Done, .Total = P.Total, .Trigger = Trigger});
                    },
                    .OnFinished = [&I](const SyncTrigger Trigger, const Result<int>& Outcome) {
                        I.Bus.Publish(Events::LibrarySyncProgress{.bFinished = true, .Error = Outcome ? std::string() : Outcome.error().ToString(), .Trigger = Trigger});
                    },
                    .OnRefreshed = {},
                });
    Scheduler->SetPeriodicInterval(std::chrono::minutes{std::clamp(Options.LibrarySyncIntervalMinutes, 0, 24 * 60)});
    Scheduler->SetAutomaticAllowed(I.CurrentPolicy().bBackgroundSync);
    {
        std::scoped_lock Serial(I.PolicyApplyMutex); // the network callback already runs ApplyNetworkPolicy
        I.Scheduler = std::move(Scheduler);
    }
    I.ApplyNetworkPolicy(); // a change between the two lines above
    I.Scheduler->Start();

    I.Pool.Submit([&I, PagesEpoch, DetailsEpoch](std::stop_token) {
        const auto Start = std::chrono::steady_clock::now();
        const std::size_t Loaded = I.Pages.FinishLoad(PagesEpoch);
        const auto PagesDone = std::chrono::steady_clock::now();
        // After Home's file, so the first page never waits for the albums and artists.
        const std::size_t Details = I.Details.FinishLoad(DetailsEpoch);
        YTM_LOG(LogCache, Info, "Page cache warm start: {} pages in {} us, {} albums and artists in {} us", Loaded,
                std::chrono::duration_cast<std::chrono::microseconds>(PagesDone - Start).count(), Details,
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - PagesDone).count());
    });
    // Background startup: warm library from disk, then account + backend decision, then the
    // first sync if there is no library yet (or it is older than the periodic interval).
    I.Pool.Submit([&I](std::stop_token Token) {
        const Result<void> Loaded = I.Library.LoadFromDisk();
        if (!Loaded && Loaded.error().Code != ErrorCode::NotFound) {
            YTM_LOG(LogLibrary, Warning, "Library warm start skipped: {}", Loaded.error().ToString());
        }
        const std::shared_ptr<const LibrarySnapshot> Warm = I.Library.GetLibrary();
        I.OnLibrary(Warm);
        // One accounts-list request: the default account, else the remembered one (followed by key).
        const bool bSwitched = I.ResolveIdentity(Impl::ResolveCause::Startup, Token); // a switch decided the backend and queued its own sync
        if (!bSwitched) {
            I.DecideBackend(Token);
        }
        const std::int64_t NowUnix = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const std::chrono::seconds Age{std::max<std::int64_t>(0, NowUnix - Warm->FetchedAtUnix)};
        // Only a full sync sets fetched_at: a file holding just a refreshed part (a like made
        // after a sign-in sync failed) is not a library yet.
        I.Scheduler->OnEngineStarted(Loaded.has_value() && Warm->FetchedAtUnix > 0, Age); // does nothing without a session
    });
    YTM_LOG(LogCore, Info, "Engine API v{} up ({})", EngineApiVersion, bSignedIn ? "signed in" : "signed out");
    return Self;
}

EventBus& Engine::Events() {
    return Pimpl->Bus;
}

// --- Account ---

bool Engine::IsOnline() const {
    return Pimpl->Network->IsOnline();
}

bool Engine::IsSignedIn() const {
    return Pimpl->InnerTube.HasSession();
}

std::optional<AccountInfo> Engine::GetAccount() const {
    std::scoped_lock Lock(Pimpl->StateMutex);
    return Pimpl->Account;
}

BackendDecision Engine::GetBackendDecision() const {
    std::scoped_lock Lock(Pimpl->StateMutex);
    return Pimpl->Decision;
}

// --- Accounts and brand accounts (v7) ---

AccountIdentity Engine::GetIdentity() const {
    return Pimpl->InnerTube.GetIdentity();
}

void Engine::ListAccounts(Completion<std::vector<AccountListEntry>> Done) {
    Impl& I = *Pimpl;
    I.Run<std::vector<AccountListEntry>>(std::move(Done), [&I](const std::stop_token& Token) {
        AccountManager Accounts(I.InnerTube);
        Result<std::vector<AccountListEntry>> List = Accounts.FetchAccountsList(Token);
        if (List) {
            (void)I.LearnAccounts(*List); // keeps accounts.json fresh for the next (maybe offline) start
        }
        return List;
    });
}

void Engine::SwitchIdentity(const AccountIdentity& Target, Completion<AccountInfo> Done) {
    Impl& I = *Pimpl;
    I.Run<AccountInfo>(std::move(Done), [&I, Target](const std::stop_token& Token) -> Result<AccountInfo> {
        // Re-validate: the caller may hold an identity built from anywhere.
        Result<AccountIdentity> Valid = AccountIdentity::Make(Target.AuthUser, Target.PageId);
        if (!Valid) {
            return std::unexpected(Valid.error());
        }
        if (!I.InnerTube.HasSession()) {
            return MakeError(ErrorCode::NotSignedIn, "switching accounts needs a signed-in session");
        }
        std::scoped_lock Lock(I.IdentityMutex);
        if (*Valid != I.InnerTube.GetIdentity()) {
            // The list is the only source of identities we act as: never switch to one it doesn't offer.
            AccountManager Accounts(I.InnerTube);
            Result<std::vector<AccountListEntry>> List = Accounts.FetchAccountsList(Token);
            if (!List) {
                return std::unexpected(List.error());
            }
            (void)I.LearnAccounts(*List); // the target's files are named by its account key
            const bool bListed = std::ranges::any_of(*List, [&Valid](const AccountListEntry& E) { return E.Identity == *Valid && !E.bDisabled && !E.bRemoved; });
            if (!bListed) {
                return MakeError(ErrorCode::NotFound, "that account is not available in this session any more");
            }
            I.SwitchIdentityLocked(*Valid, false, {}, Token);
        }
        std::scoped_lock StateLock(I.StateMutex);
        if (!I.Account) {
            return MakeError(ErrorCode::Unknown, "switched, but the account could not be read");
        }
        return *I.Account;
    });
}

void Engine::RemoveAccount(const std::string& Key, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, Key](const std::stop_token&) -> Result<void> {
        if (!AccountDirectory::IsValidKey(Key)) {
            return MakeError(ErrorCode::InvalidArgument, "not an account key");
        }
        if (!I.InnerTube.HasSession()) {
            return MakeError(ErrorCode::NotSignedIn, "removing an account needs a signed-in session");
        }
        std::scoped_lock Lock(I.IdentityMutex); // no switch can start while the files go
        std::string Bound;
        {
            std::scoped_lock StateLock(I.StateMutex);
            Bound = I.BoundSuffix;
        }
        std::string Suffix;
        {
            std::scoped_lock DirLock(I.DirectoryMutex);
            if (I.Directory.KeyOf(I.InnerTube.GetIdentity()) == Key) {
                return MakeError(ErrorCode::InvalidState, "that is the account in use; sign out instead");
            }
            if (I.Directory.IsRemoved(Key)) {
                return {};
            }
            if (!I.Directory.MarkRemoved(Key)) {
                return MakeError(ErrorCode::InvalidState, "too many removed accounts");
            }
            if (Result<void> Saved = I.Directory.Save(Impl::DirectoryFile()); !Saved) {
                (void)I.Directory.Restore(Key);
                return Saved;
            }
            // Only files named by this key: the unsuffixed ones only when it owns them (legacy owner).
            Suffix = I.Directory.GetLegacyOwner() == Key ? std::string() : "-" + Key;
        }
        if (Suffix == Bound) {
            // Those are the files in use (an offline, index-named start): never delete them.
            YTM_LOG(LogAuth, Warning, "The removed account's files are the ones in use; keeping them");
            return {};
        }
        // Every file the binding uses for this suffix, from the same list (ADR-0224): before, the
        // v19 detail cache and the history's quarantined copies were left behind. Links are skipped.
        const int Deleted = Impl::FilesOf(Suffix).DeleteAll();
        YTM_LOG(LogAuth, Info, "Removed an account from Unrecorded ({} file(s) deleted)", Deleted); // no names, no keys
        return {};
    });
}

void Engine::RestoreAccount(const std::string& Key, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, Key](const std::stop_token&) -> Result<void> {
        if (!AccountDirectory::IsValidKey(Key)) {
            return MakeError(ErrorCode::InvalidArgument, "not an account key");
        }
        std::scoped_lock DirLock(I.DirectoryMutex);
        if (I.Directory.Restore(Key)) {
            return I.Directory.Save(Impl::DirectoryFile());
        }
        return {};
    });
}

void Engine::SignIn(Completion<AccountInfo> Done, const bool bAddAccount) {
    Impl& I = *Pimpl;
    std::scoped_lock LoginLock(I.LoginMutex);
    if (I.LoginThread.joinable()) {
        I.LoginThread.join(); // a previous window already closed
    }
    // The login window needs its own STA thread with a message loop; never the GUI thread.
    I.LoginThread = std::jthread([&I, Done = std::move(Done), bAddAccount](std::stop_token Token) {
        Result<CookieJar> Jar =
            RunInteractiveLogin(LoginOptions{.ProfileDirectory = Paths::GetLocalDir() / "webview2-login", .StopToken = Token, .bAddAccount = bAddAccount});
        if (Jar && Token.stop_requested()) {
            Jar = MakeError(ErrorCode::Cancelled, "sign-out requested while signing in"); // never resurrect the session
        }
        if (!Jar) {
            if (Done) { Done(std::unexpected(Jar.error())); }
            return;
        }
        if (Result<void> Saved = I.Credentials.Save(*Jar); !Saved) {
            if (Done) { Done(std::unexpected(Saved.error())); }
            return;
        }
        I.InnerTube.SetCookies(std::move(*Jar));
        I.Scheduler->DropPendingRefreshes(); // edits of the previous session are not re-fetched as this one
        I.ForgetAccounts();                   // a new session's AuthUser indices may mean other people
        I.Pages.Clear();                      // v14: pages shown signed out (or to the last session) are not this account's
        I.Details.Clear();                    // v19: nor are its albums and artists (a subscribe state is an account's)
        I.ResetIdentity(Token, /*bThenDecide*/ false);
        if (!I.ResolveIdentity(Impl::ResolveCause::SignIn, Token)) { // v13: its first account's files, by key (one request)
            I.DecideBackend(Token);
        }
        // The library on disk may be empty or another person's: sync it now, in the background (ADR-0170).
        I.Scheduler->RequestFullSync(SyncTrigger::SignIn);
        std::optional<AccountInfo> Account;
        {
            std::scoped_lock Lock(I.StateMutex);
            Account = I.Account;
        }
        if (Done) {
            Done(Account ? Result<AccountInfo>(*Account) : Result<AccountInfo>(MakeError(ErrorCode::Unknown, "signed in, but the account could not be read")));
        }
    });
}

void Engine::SignOut(Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I](const std::stop_token& Token) -> Result<void> {
        // 1. Close an open sign-in window first, so it can't save a session after we clear it.
        {
            std::scoped_lock LoginLock(I.LoginMutex);
            if (I.LoginThread.joinable()) {
                I.LoginThread.request_stop();
                I.LoginThread.join();
            }
        }
        if (Result<void> Cleared = I.Credentials.Clear(); !Cleared) {
            return Cleared;
        }
        I.InnerTube.SetCookies(CookieJar{});
        I.Scheduler->DropPendingRefreshes();
        I.Bootstrap.Invalidate();
        I.ForgetAccounts();
        {
            std::scoped_lock DirLock(I.DirectoryMutex); // v16: a full sign-out starts the next session clean
            if (!I.Directory.GetRemoved().empty()) {
                I.Directory.ClearRemoved();
                (void)I.Directory.Save(Impl::DirectoryFile());
            }
        }
        I.Pages.Clear(); // v14: the account's cached pages (a personal Home) go with the session
        I.Details.Clear(); // v19: and its albums and artists
        I.ResetIdentity(Token, /*bThenDecide*/ false); // nothing of another identity outlives the session

        // 2. Tear down the fallback player: it has the Google session in its WebView2 profile
        //    and would keep the folder locked. Nothing may re-create it until the wipe is done.
        std::unique_ptr<FallbackBackend> Retired;
        {
            std::scoped_lock Lock(I.FallbackMutex);
            I.bFallbackBlocked = true;
            Retired = std::move(I.Fallback);
        }
        I.Controller->DetachFallback();
        Retired.reset(); // joins its STA thread; the controller no longer points at it

        // 3. Clear the profile's browsing data and delete the folder (docs/engine/AUTH.md, Sign-out).
        Result<void> Wiped = DeleteLoginProfile(Paths::GetLocalDir() / "webview2-login");
        {
            std::scoped_lock Lock(I.FallbackMutex);
            I.bFallbackBlocked = false;
        }
        I.DecideBackend(Token);
        if (!Wiped) {
            // Signed out in every other respect; the caller must still learn the cookies may survive on disk.
            YTM_LOG(LogAuth, Warning, "Signed out, but the WebView2 profile could not be deleted: {}", Wiped.error().ToString());
            return MakeError(ErrorCode::IoError, "signed out, but the browser profile could not be deleted: " + Wiped.error().Message);
        }
        return {};
    });
}

// --- Browse / search ---

void Engine::Browse(const std::string& BrowseId, Completion<ShelfPage> Done) {
    Pimpl->BrowseCached(PageCache::KeyOf(BrowseId, {}), std::move(Done), [this, BrowseId](const std::stop_token& T) { return Pimpl->Api.GetShelfPage(BrowseId, {}, T); });
}

void Engine::Browse(const std::string& BrowseId, const std::string& Params, Completion<ShelfPage> Done) {
    Pimpl->BrowseCached(PageCache::KeyOf(BrowseId, Params), std::move(Done),
                        [this, BrowseId, Params](const std::stop_token& T) { return Pimpl->Api.GetShelfPage(BrowseId, Params, T); });
}

std::optional<CachedShelfPage> Engine::GetCachedPage(const std::string& BrowseId, const std::string& Params) const {
    return Pimpl->Pages.Get(PageCache::KeyOf(BrowseId, Params));
}

void Engine::BrowseContinuation(const std::string& Token, Completion<ShelfPage> Done) {
    Pimpl->Run<ShelfPage>(std::move(Done), [this, Token](const std::stop_token& T) { return Pimpl->Api.GetContinuation(Token, T); });
}

void Engine::GetPlaylist(const std::string& PlaylistId, Completion<Playlist> Done) {
    Pimpl->Run<Playlist>(std::move(Done), [this, PlaylistId](const std::stop_token& T) { return Pimpl->Api.GetPlaylist(PlaylistId, 5000, T); });
}

void Engine::GetPlaylistFirstPage(const std::string& PlaylistId, Completion<Playlist> Done) {
    Pimpl->Run<Playlist>(std::move(Done), [this, PlaylistId](const std::stop_token& T) { return Pimpl->Api.GetPlaylistFirstPage(PlaylistId, T); });
}

void Engine::GetPlaylistContinuation(const std::string& ContinuationToken, Completion<Playlist> Done) {
    Pimpl->Run<Playlist>(std::move(Done), [this, ContinuationToken](const std::stop_token& T) { return Pimpl->Api.GetPlaylistContinuation(ContinuationToken, T); });
}

void Engine::GetAlbum(const std::string& BrowseId, Completion<Album> Done) {
    const std::uint64_t Epoch = Pimpl->Details.GetEpoch(); // a switch while this runs drops the result from the cache
    Pimpl->Run<Album>(std::move(Done), [this, BrowseId, Epoch](const std::stop_token& T) {
        Result<Album> Value = Pimpl->Api.GetAlbum(BrowseId, T);
        if (Value) {
            Album Stored = *Value;
            Stored.BrowseId = BrowseId; // under the id it was asked for: what the next open looks up
            if (const std::optional<CachedAlbum> Before = Pimpl->Details.GetAlbum(BrowseId)) {
                ArtworkIdentity::KeepShown(Before->Value, Stored, Pimpl->StoredArtUsable()); // ADR-0213
            }
            (void)Pimpl->Details.PutAlbum(Stored, Impl::NowEpochMs(), Epoch);
        }
        return Value;
    });
}

void Engine::GetArtist(const std::string& ChannelId, Completion<Artist> Done) {
    const std::uint64_t Epoch = Pimpl->Details.GetEpoch();
    Pimpl->Run<Artist>(std::move(Done), [this, ChannelId, Epoch](const std::stop_token& T) {
        Result<Artist> Value = Pimpl->Api.GetArtist(ChannelId, T);
        if (Value) {
            Artist Stored = *Value;
            Stored.ChannelId = ChannelId;
            if (const std::optional<CachedArtist> Before = Pimpl->Details.GetArtist(ChannelId)) {
                ArtworkIdentity::KeepShown(Before->Value, Stored, Pimpl->StoredArtUsable()); // ADR-0213
            }
            (void)Pimpl->Details.PutArtist(Stored, Impl::NowEpochMs(), Epoch);
        }
        return Value;
    });
}

std::optional<CachedAlbum> Engine::GetCachedAlbum(const std::string& BrowseId) const {
    return Pimpl->Details.GetAlbum(BrowseId);
}

std::optional<CachedArtist> Engine::GetCachedArtist(const std::string& ChannelId) const {
    return Pimpl->Details.GetArtist(ChannelId);
}

void Engine::GetCharts(const std::string& CountryCode, Completion<ShelfPage> Done) {
    Pimpl->BrowseCached(PageCache::KeyOf("FEmusic_charts", CountryCode), std::move(Done),
                        [this, CountryCode](const std::stop_token& T) { return Pimpl->Api.GetCharts(CountryCode, T); });
}

void Engine::Search(const std::string& Query, const std::string& ChipParams, Completion<Pages::SearchResults> Done) {
    Pimpl->Run<Pages::SearchResults>(std::move(Done), [this, Query, ChipParams](const std::stop_token& T) { return Pimpl->Api.Search(Query, ChipParams, T); });
}

void Engine::GetSearchSuggestions(const std::string& Partial, Completion<std::vector<std::string>> Done) {
    Pimpl->Run<std::vector<std::string>>(std::move(Done), [this, Partial](const std::stop_token& T) { return Pimpl->Api.GetSearchSuggestions(Partial, T); });
}

std::vector<LibraryHit> Engine::SearchLibrary(const std::string& Query, const std::string& PlaylistId, const std::size_t MaxResults) const {
    // Hold the snapshot while reading: hits point into it until they're copied out below.
    std::shared_ptr<const LibrarySnapshot> Snapshot;
    std::shared_ptr<const SearchEngine> Index;
    {
        std::scoped_lock Lock(Pimpl->StateMutex);
        Snapshot = Pimpl->SearchSnapshot;
        Index = Pimpl->Search;
    }
    std::vector<LibraryHit> Out;
    for (const SearchHit& Hit : PlaylistId.empty() ? Index->SearchLibraryWide(Query, MaxResults) : Index->SearchInScope(Query, PlaylistId, MaxResults)) {
        if (Hit.Item) {
            Out.push_back(LibraryHit{*Hit.Item, Hit.PlaylistId, Hit.Position, Hit.Score});
        }
    }
    return Out;
}

// --- Library ---

std::shared_ptr<const LibrarySnapshot> Engine::GetLibrary() const {
    return Pimpl->Library.GetLibrary();
}

void Engine::SyncLibrary(Completion<int> Done) {
    Pimpl->Scheduler->RequestFullSync(SyncTrigger::Manual, std::move(Done));
}

bool Engine::IsLibrarySyncing() const {
    return Pimpl->Scheduler->IsSyncing();
}

void Engine::SetLibrarySyncInterval(const int Minutes) {
    Pimpl->Scheduler->SetPeriodicInterval(std::chrono::minutes{std::clamp(Minutes, 0, 24 * 60)});
}

void Engine::SetAppActive(const bool bActive) {
    Pimpl->Scheduler->SetAppActive(bActive);
}

// --- Playback ---

void Engine::PlayTracks(const std::vector<Track>& Tracks, const std::size_t StartIndex, QueueContext Context) {
    Pimpl->Queue.SetQueue(Tracks, StartIndex, std::move(Context));
    Pimpl->Controller->PlayCurrent();
}

void Engine::PlayRadio(const std::string& VideoId, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, VideoId](const std::stop_token& T) -> Result<void> {
        // A song's radio is the watch playlist "RDAMVM<videoId>", as YouTube Music's own "Start
        // radio" asks for. Without a playlist id `next` answers with just that song, so the queue
        // held one track and stopped after it (fixed 2026-11-28).
        const std::string RadioId = RadioPlaylistFor(VideoId);
        Result<Pages::WatchNext> Next = I.Api.GetWatchNext(VideoId, RadioId, T);
        if (!Next) {
            return std::unexpected(Next.error());
        }
        if (Next->Queue.empty()) {
            return MakeError(ErrorCode::NotFound, "no radio for this track");
        }
        QueueContext Context;
        Context.Type = QueueContext::Kind::Radio;
        // The continuation needs the radio's id; the answer usually echoes it.
        Context.RadioPlaylistId = Next->PlaylistId.empty() ? RadioId : Next->PlaylistId;
        I.Queue.SetQueue(Next->Queue, 0, std::move(Context));
        I.Controller->PlayCurrent();
        return {};
    });
}

void Engine::PlayWatchPlaylist(const std::string& PlaylistId, const std::string& VideoId, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, PlaylistId, VideoId](const std::stop_token& T) -> Result<void> {
        if (PlaylistId.empty()) {
            return MakeError(ErrorCode::InvalidArgument, "no playlist to play");
        }
        Result<Pages::WatchNext> Next = I.Api.GetWatchNext(VideoId, PlaylistId, T);
        if (!Next) {
            return std::unexpected(Next.error());
        }
        if (Next->Queue.empty()) {
            return MakeError(ErrorCode::NotFound, "nothing to play in this mix");
        }
        QueueContext Context;
        Context.Type = QueueContext::Kind::Radio;
        Context.RadioPlaylistId = Next->PlaylistId.empty() ? PlaylistId : Next->PlaylistId;
        I.Queue.SetQueue(Next->Queue, 0, std::move(Context));
        I.Controller->PlayCurrent();
        return {};
    });
}

PlaybackController& Engine::Playback() {
    return *Pimpl->Controller;
}

QueueModel& Engine::Queue() {
    return Pimpl->Queue;
}

void Engine::ListOutputDevices(Completion<std::vector<OutputDevice>> Done) {
    Pimpl->Run<std::vector<OutputDevice>>(std::move(Done), [](const std::stop_token&) -> Result<std::vector<OutputDevice>> { return unsignedhx::ListOutputDevices(); });
}

void Engine::SetOutputDevice(const std::string& DeviceId) {
    Pimpl->Controller->SetOutputDevice(DeviceId);
}

void Engine::GetRelated(const std::string& VideoId, Completion<ShelfPage> Done) {
    Impl& I = *Pimpl;
    I.Run<ShelfPage>(std::move(Done), [&I, VideoId](const std::stop_token& T) -> Result<ShelfPage> {
        Result<Pages::WatchNext> Next = I.Api.GetWatchNext(VideoId, {}, T);
        if (!Next) {
            return std::unexpected(Next.error());
        }
        if (Next->RelatedBrowseId.empty()) {
            return ShelfPage{}; // no related tab for this track: an empty page, not an error
        }
        return I.Api.GetShelfPage(Next->RelatedBrowseId, {}, T);
    });
}

// --- Mutations ---

void Engine::RateTrack(const std::string& VideoId, const LikeStatus Rating, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, VideoId, Rating](const std::stop_token& T) {
        return I.Mutate<void>(
            {{LibrarySection::Liked, {}}},
            [&I, &VideoId, Rating](LibrarySnapshot& S) {
                return LibraryEdits::ApplyTrackRating(S, VideoId, Rating, [&I](const std::string& Id) { return I.LookupTrack(Id); });
            },
            [&I, &VideoId, Rating, &T] { return I.Api.RateTrack(VideoId, Rating, T); });
    });
}

void Engine::RatePlaylist(const std::string& PlaylistId, const LikeStatus Rating, Completion<void> Done, const std::string& AlbumBrowseId) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, PlaylistId, Rating, AlbumBrowseId](const std::stop_token& T) {
        const LibrarySection Section = LibraryEdits::IsAlbumPlaylist(PlaylistId) ? LibrarySection::Albums : LibrarySection::PlaylistList;
        return I.Mutate<void>(
            {{Section, {}}},
            [&PlaylistId, Rating, &AlbumBrowseId](LibrarySnapshot& S) { return LibraryEdits::ApplyPlaylistRating(S, PlaylistId, Rating, AlbumBrowseId); },
            [&I, &PlaylistId, Rating, &T] { return I.Api.RatePlaylist(PlaylistId, Rating, T); });
    });
}

void Engine::CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy, Completion<std::string> Done) {
    CreatePlaylist(Title, Description, Privacy, std::vector<std::string>{}, std::move(Done));
}

void Engine::CreatePlaylist(const std::string& Title, const std::string& Description, const std::string& Privacy, const std::vector<std::string>& VideoIds,
                            Completion<std::string> Done) {
    Impl& I = *Pimpl;
    I.Run<std::string>(std::move(Done), [&I, Title, Description, Privacy, VideoIds](const std::stop_token& T) -> Result<std::string> {
        const std::uint64_t Epoch = I.Library.GetEpoch();
        Result<std::string> Created = I.Api.CreatePlaylist(Title, Description, Privacy, VideoIds, T);
        if (!Created) {
            return Created;
        }
        // Only now is the id known: add it locally, then confirm the list and its tracks.
        (void)I.Library.Update([&](LibrarySnapshot& S) {
            return LibraryEdits::AddCreatedPlaylist(S, *Created, Title, Description, Privacy, VideoIds, [&I](const std::string& Id) { return I.LookupTrack(Id); });
        }, Epoch);
        if (I.Library.GetEpoch() == Epoch) {
            I.Scheduler->NoteLocalChange({{LibrarySection::PlaylistList, {}}, {LibrarySection::Playlist, *Created}});
        }
        return Created;
    });
}

void Engine::DeletePlaylist(const std::string& PlaylistId, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, PlaylistId](const std::stop_token& T) {
        return I.Mutate<void>(
            {{LibrarySection::PlaylistList, {}}}, [&PlaylistId](LibrarySnapshot& S) { return LibraryEdits::RemovePlaylist(S, PlaylistId); },
            [&I, &PlaylistId, &T] { return I.Api.DeletePlaylist(PlaylistId, T); });
    });
}

void Engine::EditPlaylist(const std::string& PlaylistId, const std::vector<PlaylistEdit>& Edits, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, PlaylistId, Edits](const std::stop_token& T) {
        const std::string Bare = PlaylistId.starts_with("VL") ? PlaylistId.substr(2) : PlaylistId;
        return I.Mutate<void>(
            {{LibrarySection::Playlist, Bare}},
            [&I, &Bare, &Edits](LibrarySnapshot& S) {
                return LibraryEdits::ApplyPlaylistEdits(S, Bare, Edits, [&I](const std::string& Id) { return I.LookupTrack(Id); });
            },
            [&I, &PlaylistId, &Edits, &T] { return I.Api.EditPlaylist(PlaylistId, Edits, T); });
    });
}

void Engine::SetSubscribed(const std::string& ChannelId, const bool bSubscribe, Completion<void> Done, const std::string& Params) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, ChannelId, bSubscribe, Params](const std::stop_token& T) {
        return I.Mutate<void>(
            {{LibrarySection::Subscriptions, {}}}, [&ChannelId, bSubscribe](LibrarySnapshot& S) { return LibraryEdits::ApplySubscription(S, ChannelId, bSubscribe); },
            [&I, &ChannelId, bSubscribe, &T, &Params] {
                Result<void> Sent = I.Api.SetSubscribed(ChannelId, bSubscribe, T, Params);
                if (Sent) {
                    I.Details.PatchArtistSubscribed(ChannelId, bSubscribe); // v19: the cached page says so too
                }
                return Sent;
            });
    });
}

// --- Listening history (v3) ---

void Engine::GetListeningHistory(const int Limit, Completion<std::vector<PlayRecord>> Done) {
    // HistoryRecorder queries block until its writer thread answers: run them on the pool, never the caller.
    Pimpl->Run<std::vector<PlayRecord>>(std::move(Done), [this, Limit](const std::stop_token&) -> Result<std::vector<PlayRecord>> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return std::vector<PlayRecord>{};
        }
        return History->GetRecentPlays(Limit);
    });
}

void Engine::DeleteHistoryPlay(const std::string& InstanceId, Completion<void> Done) {
    Pimpl->Run<void>(std::move(Done), [this, InstanceId](const std::stop_token&) -> Result<void> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return MakeError(ErrorCode::InvalidState, "listening history is unavailable");
        }
        return History->DeletePlay(InstanceId);
    });
}

void Engine::ClearListeningHistory(Completion<void> Done) {
    Pimpl->Run<void>(std::move(Done), [this](const std::stop_token&) -> Result<void> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return MakeError(ErrorCode::InvalidState, "listening history is unavailable");
        }
        return History->DeleteAll();
    });
}

// --- One-time YouTube Music history import (v6) ---

namespace {
    HistoryImportStatus ToStatus(const BackfillProgress& P, const bool bRunning) {
        return HistoryImportStatus{.State = P.State, .Pages = P.PagesFetched, .Rows = P.RowsImported, .bHitPageCap = P.bHitPageCap,
                                   .FinishedAtUtc = P.FinishedAtUtc, .bRunning = bRunning};
    }
} // namespace

void Engine::GetHistoryImportStatus(Completion<HistoryImportStatus> Done) {
    Pimpl->Run<HistoryImportStatus>(std::move(Done), [this](const std::stop_token&) -> Result<HistoryImportStatus> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return MakeError(ErrorCode::InvalidState, "listening history is unavailable");
        }
        return ToStatus(History->GetBackfillProgress(), Pimpl->bHistoryImportRunning.load());
    });
}

void Engine::ImportYouTubeHistory(Completion<HistoryImportStatus> Done) {
    Pimpl->Run<HistoryImportStatus>(std::move(Done), [this](const std::stop_token& Token) -> Result<HistoryImportStatus> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return MakeError(ErrorCode::InvalidState, "listening history is unavailable");
        }
        if (!Pimpl->InnerTube.HasSession()) {
            return MakeError(ErrorCode::NotSignedIn, "the history import needs a signed-in session");
        }
        if (Pimpl->bHistoryImportRunning.exchange(true)) {
            return MakeError(ErrorCode::InvalidState, "the history import is already running");
        }
        // Holds this identity's recorder: a switch mid-import leaves the import writing where it started.
        HistoryBackfill Backfill(*History, HistoryBackfill::FromMusicApi(Pimpl->Api));
        Result<BackfillProgress> Outcome = Backfill.Run(Token);
        Pimpl->bHistoryImportRunning.store(false);
        if (!Outcome) {
            return std::unexpected(Outcome.error());
        }
        return ToStatus(*Outcome, false);
    });
}

void Engine::GetImportedHistory(const int Limit, Completion<std::vector<ImportedHistoryEntry>> Done) {
    Pimpl->Run<std::vector<ImportedHistoryEntry>>(std::move(Done), [this, Limit](const std::stop_token&) -> Result<std::vector<ImportedHistoryEntry>> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return std::vector<ImportedHistoryEntry>{};
        }
        return History->GetImportedHistory(Limit);
    });
}

void Engine::DeleteImportedHistory(Completion<void> Done) {
    Pimpl->Run<void>(std::move(Done), [this](const std::stop_token&) -> Result<void> {
        const auto History = Pimpl->CurrentHistory();
        if (!History) {
            return MakeError(ErrorCode::InvalidState, "listening history is unavailable");
        }
        return History->DeleteImportedHistory();
    });
}

// --- Settings and offline (v3) ---

AudioCacheInfo Engine::GetAudioCacheInfo() const {
    AudioCacheInfo Info;
    const AudioCacheManager* Cache = Pimpl->AudioCache.get();
    if (!Cache) {
        return Info;
    }
    Info.bAvailable = true;
    const std::u8string Dir = Paths::GetAudioCacheDir().u8string();
    Info.Directory.assign(Dir.begin(), Dir.end());
    // One inventory copy, so the totals and the list agree.
    std::vector<CacheEntry> Rows = Cache->GetInventory();
    Info.TrackCount = Rows.size();
    for (CacheEntry& Row : Rows) {
        Info.TotalBytes += Row.Bytes;
        if (Row.bPinned) {
            Info.PinnedBytes += Row.Bytes;
            Info.Downloads.push_back(std::move(Row));
        }
    }
    std::ranges::sort(Info.Downloads, [](const CacheEntry& A, const CacheEntry& B) { return A.LastPlayedUnix > B.LastPlayedUnix; });
    return Info;
}

void Engine::SetAudioCacheLimit(const std::uint64_t MaxBytes) {
    Impl& I = *Pimpl;
    // Eviction deletes files: never on the caller's (GUI) thread.
    I.Pool.Submit([&I, MaxBytes](std::stop_token) {
        if (I.AudioCache) {
            I.AudioCache->SetMaxBytes(MaxBytes);
        }
    });
}

void Engine::ClearAudioCache(Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I](const std::stop_token&) -> Result<void> {
        if (!I.AudioCache) {
            return MakeError(ErrorCode::InvalidState, "the audio cache isn't available");
        }
        return I.AudioCache->Clear(/*bIncludePinned*/ false);
    });
}

void Engine::SetDownloaded(const std::string& VideoId, const bool bDownloaded, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Pool.Submit([&I, VideoId, bDownloaded, Done = std::move(Done)](std::stop_token) mutable {
        const auto Answer = [&Done](Result<void> Outcome) {
            if (Done) {
                Done(std::move(Outcome));
            }
        };
        if (!I.AudioCache || !I.Downloads) {
            Answer(MakeError(ErrorCode::InvalidState, "the audio cache isn't available"));
            return;
        }
        if (!bDownloaded) {
            Answer(I.Downloads->Unpin({VideoId}));
            return;
        }
        if (!I.AudioCache->IsCached(VideoId)) {
            // Signed out, streams stop after about a minute (ADR-0017): a download would be truncated.
            if (!I.InnerTube.HasSession() && !I.Options.DownloadOpener) {
                Answer(MakeError(ErrorCode::NotSignedIn, "sign in to download"));
                return;
            }
            // v22 (ADR-0343): an explicit download obeys "Download using mobile data" too. Who waits
            // for an answer gets one now; QueueDownloads leaves the track waiting for Wi-Fi instead.
            if (const NetworkPolicyDecision Policy = I.CurrentPolicy(); !Policy.bDownloads) {
                Answer(MakeError(ErrorCode::NetworkUnavailable, Policy.Kind == NetworkKind::Metered
                                                                    ? "downloads wait for Wi-Fi (Settings: Download using mobile data)"
                                                                    : "offline"));
                return;
            }
        }
        // v24: one path for every download, so this one resumes and shows its state too.
        {
            std::scoped_lock Lock(I.DownloadWaitersMutex);
            I.DownloadWaiters.emplace(VideoId, std::move(Done));
        }
        I.Downloads->Enqueue({DownloadTrack{.VideoId = VideoId}});
        I.Downloads->Persist();
        I.AnswerDownloadWaiters(); // already a download: nothing was queued
    });
}

bool Engine::IsDownloaded(const std::string& VideoId) const {
    if (!Pimpl->AudioCache) {
        return false;
    }
    return Pimpl->AudioCache->IsPinned(VideoId); // no inventory copy: playlist rows ask once per track
}

void Engine::SetLoudnessNormalization(const bool bEnabled) {
    Pimpl->Native->SetNormalization(bEnabled);
}

void Engine::SetCrossfadeSeconds(const int Seconds) {
    // The player mixes with this length; the controller plans the pre-load with it (ADR-0247).
    const std::chrono::milliseconds Length = std::chrono::seconds{std::clamp(Seconds, 0, 12)};
    Pimpl->Native->GetPlayer().SetCrossfade(Length);
    Pimpl->Controller->SetCrossfade(Length);
}

void Engine::SetGapless(const bool bEnabled) {
    Pimpl->Controller->SetGapless(bEnabled);
}

void Engine::SetNetworkPolicy(const NetworkPolicySettings& Settings) {
    {
        std::scoped_lock Lock(Pimpl->PolicyMutex);
        if (Pimpl->PolicySettings == Settings) {
            return;
        }
        Pimpl->PolicySettings = Settings;
    }
    Pimpl->ApplyNetworkPolicy(/*bSettingsChanged*/ true);
}

NetworkPolicySettings Engine::GetNetworkPolicySettings() const {
    std::scoped_lock Lock(Pimpl->PolicyMutex);
    return Pimpl->PolicySettings;
}

NetworkPolicyDecision Engine::GetNetworkPolicy() const {
    return Pimpl->CurrentPolicy();
}

void Engine::SetSleepTimer(const std::chrono::milliseconds Length) {
    Pimpl->Sleep->Start(Length);
}

void Engine::SetSleepTimerEndOfTrack() {
    Pimpl->Sleep->StartEndOfTrack();
}

void Engine::CancelSleepTimer() {
    Pimpl->Sleep->Cancel();
}

SleepTimerState Engine::GetSleepTimer() const {
    return Pimpl->Sleep->GetState();
}

MusicApi& Engine::Music() { return Pimpl->Api; }

std::filesystem::path Engine::GetListeningDbPath() const {
    // Per identity since 1.7.3 (the MCP branch predates it): the active account's own history,
    // as opened (v13: named by account key, which a later accounts list must not re-point).
    std::scoped_lock Lock(Pimpl->HistoryMutex);
    return Pimpl->ListeningPath;
}

// --- Assistant and Liner Notes (v10 on the assistant branch, plan 13.7, 13.8) ---

AssistantService& Engine::Assistant() { return Pimpl->AssistantSvc; }

void Engine::GetLinerNotes(const int Year, Completion<LinerNotesStory> Done) {
    Pimpl->Run<LinerNotesStory>(std::move(Done), [this, Year](const std::stop_token&) -> Result<LinerNotesStory> {
        Result<ListeningSummary> Summary = Pimpl->LinerNotesSummary(GetListeningDbPath(), Year);
        if (!Summary) {
            return std::unexpected(Summary.error());
        }
        return LinerNotes::Build(*Summary, Year);
    });
}

void Engine::NarrateLinerNotes(const int Year, Completion<std::string> Done) {
    Pimpl->Run<void>({}, [this, Year, Done = std::move(Done)](const std::stop_token&) mutable -> Result<void> {
        Result<ListeningSummary> Summary = Pimpl->LinerNotesSummary(GetListeningDbPath(), Year);
        if (!Summary) {
            Done(std::unexpected(Summary.error()));
            return {};
        }
        if (Summary->Plays == 0) {
            Done(MakeError(ErrorCode::NotFound, "nothing was played that year"));
            return {};
        }
        // Only the stats go out, as quoted data; the reply is reduced to plain text.
        Pimpl->AssistantSvc.Narrate(LinerNotes::NarrativeInstruction(Year), LinerNotes::NarrativeData(*Summary, Year),
                                    [Done = std::move(Done)](Result<std::string> Text) {
                                        if (!Text) {
                                            Done(std::unexpected(Text.error()));
                                            return;
                                        }
                                        Done(LinerNotes::CleanNarrative(*Text));
                                    });
        return {};
    });
}

// --- Offline downloads ---

void Engine::DownloadTracks(const std::vector<std::string>& VideoIds) {
    std::vector<DownloadTrack> Tracks;
    Tracks.reserve(VideoIds.size());
    for (const std::string& Id : VideoIds) {
        Tracks.push_back({.VideoId = Id});
    }
    QueueDownloads(Tracks);
}

void Engine::QueueDownloads(const std::vector<DownloadTrack>& Tracks) {
    if (Pimpl->Downloads) {
        Pimpl->Downloads->Enqueue(Tracks);
        Pimpl->SaveDownloadQueue();
    }
}

void Engine::RetryDownloads() {
    if (Pimpl->Downloads) {
        Pimpl->Downloads->RetryFailed();
        Pimpl->SaveDownloadQueue();
    }
}

void Engine::CancelDownloads() {
    Impl& I = *Pimpl;
    I.Pool.Submit([&I](std::stop_token) { // rewrites the sealed inventory: pool, not the caller's thread
        if (I.Downloads) {
            I.Downloads->CancelAll();
        }
    });
}

void Engine::RemoveAllDownloads(Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I](const std::stop_token&) -> Result<void> {
        if (!I.Downloads) {
            return MakeError(ErrorCode::InvalidState, "audio cache unavailable");
        }
        return I.Downloads->RemoveAll();
    });
}

DownloadItem Engine::GetDownloadItem(const std::string& VideoId) const {
    return Pimpl->Downloads ? Pimpl->Downloads->GetItem(VideoId) : DownloadItem{.Track = {.VideoId = VideoId}};
}

std::vector<DownloadItem> Engine::GetDownloadItems() const {
    return Pimpl->Downloads ? Pimpl->Downloads->GetItems() : std::vector<DownloadItem>{};
}

DownloadSummary Engine::GetDownloadSummary() const {
    return Pimpl->Downloads ? Pimpl->Downloads->GetSummary() : DownloadSummary{};
}

void Engine::SetDownloadsSuspended(const bool bSuspend) {
    if (Pimpl->Downloads) {
        Pimpl->Downloads->SetSuspended(bSuspend);
    }
}

void Engine::RemoveDownloads(const std::vector<std::string>& VideoIds, Completion<void> Done) {
    Impl& I = *Pimpl;
    I.Run<void>(std::move(Done), [&I, VideoIds](const std::stop_token&) -> Result<void> {
        if (!I.Downloads) {
            return MakeError(ErrorCode::InvalidState, "audio cache unavailable");
        }
        return I.Downloads->Unpin(VideoIds); // rewrites the sealed inventory: pool, not the caller's thread
    });
}

bool Engine::IsDownloadPending(const std::string& VideoId) const {
    return Pimpl->Downloads && Pimpl->Downloads->IsPending(VideoId);
}

// --- Lyrics / images ---

void Engine::GetLyrics(const std::string& VideoId, Completion<std::optional<Pages::PlainLyrics>> Done) {
    Pimpl->Run<std::optional<Pages::PlainLyrics>>(std::move(Done), [this, VideoId](const std::stop_token& T) -> Result<std::optional<Pages::PlainLyrics>> {
        Result<Pages::WatchNext> Next = Pimpl->Api.GetWatchNext(VideoId, {}, T);
        if (!Next) {
            return std::unexpected(Next.error());
        }
        if (Next->LyricsBrowseId.empty()) {
            return std::optional<Pages::PlainLyrics>{};
        }
        return Pimpl->Api.GetLyrics(Next->LyricsBrowseId, T);
    });
}

void Engine::GetSyncedLyrics(const std::string& VideoId, Completion<std::optional<Lyrics::Document>> Done) {
    Impl& I = *Pimpl;
    I.Run<std::optional<Lyrics::Document>>(std::move(Done), [&I, VideoId](const std::stop_token& T) -> Result<std::optional<Lyrics::Document>> {
        // Only called on a cache miss: one `next` gives the lyrics page and usually the metadata.
        const auto Describe = [&I, &VideoId](const std::stop_token& Token) -> Result<Lyrics::TrackQuery> {
            Lyrics::TrackQuery Query{.VideoId = VideoId};
            const auto Fill = [&Query](const Track& Song) {
                if (Query.Title.empty()) {
                    Query.Title = Song.Title;
                }
                if (Query.Artist.empty() && !Song.Artists.empty()) {
                    Query.Artist = Song.Artists.front().Name;
                }
                if (Query.Album.empty()) {
                    Query.Album = Song.Album.Name;
                }
                if (Query.DurationMs <= 0 && Song.DurationSeconds > 0) {
                    Query.DurationMs = static_cast<std::int64_t>(Song.DurationSeconds) * 1000;
                }
            };
            Result<Pages::WatchNext> Next = I.Api.GetWatchNext(VideoId, {}, Token);
            if (!Next) {
                return std::unexpected(Next.error());
            }
            Query.LyricsBrowseId = Next->LyricsBrowseId;
            for (const Track& Song : Next->Queue) {
                if (Song.VideoId == VideoId) {
                    Fill(Song);
                    break;
                }
            }
            for (const QueueItem& Item : I.Queue.GetItems()) {
                if (Item.Song.VideoId == VideoId) {
                    Fill(Item.Song);
                    break;
                }
            }
            if (Query.Title.empty() || Query.Artist.empty() || Query.DurationMs <= 0) {
                if (Result<std::vector<Track>> Tracks = I.Api.GetQueueTracks({VideoId}, Token); Tracks && !Tracks->empty()) {
                    Fill(Tracks->front());
                }
            }
            return Query;
        };
        Result<std::optional<Lyrics::Document>> Doc = I.LyricsPipeline.Get(VideoId, Describe, T);
        if (Doc && *Doc) {
            YTM_LOG(LogLyrics, Info, "{}: {} lines from {} ({})", VideoId, (*Doc)->Lines.size(), (*Doc)->Attribution, (*Doc)->bSynced ? "synced" : "unsynced");
        }
        return Doc;
    });
}

void Engine::SetLyricsOffset(const std::string& VideoId, const std::int64_t OffsetMs) {
    Impl& I = *Pimpl;
    I.Pool.Submit([&I, VideoId, OffsetMs](std::stop_token) {
        if (Result<std::int64_t> Saved = I.LyricsPipeline.SetOffset(VideoId, OffsetMs); !Saved) {
            YTM_LOG(LogLyrics, Warning, "lyrics offset not saved: {}", Saved.error().ToString());
        }
    });
}

void Engine::SetLrclibEnabled(const bool bEnabled) {
    Pimpl->LyricsLrclib.SetEnabled(bEnabled);
}

// --- Updates ---

void Engine::CheckForUpdate(const bool bForce, Completion<UpdateCheckResult> Done) {
    Pimpl->Run<UpdateCheckResult>(std::move(Done), [this, bForce](const std::stop_token& T) {
        return Pimpl->Updates.Check(bForce, std::chrono::system_clock::now(), T);
    });
}

std::chrono::milliseconds Engine::GetPlaybackPosition() const {
    return Pimpl->Controller ? Pimpl->Controller->GetLivePosition() : std::chrono::milliseconds{0};
}

void Engine::GetThumbnail(const std::string& Url, const int SizePx, Completion<std::string> Done) {
    Pimpl->Run<std::string>(std::move(Done), [this, Url, SizePx](const std::stop_token& T) { return Pimpl->Thumbnails.Get(Url, SizePx, T); });
}

// --- The Jam (v6) ---

JamClient& Engine::Jam() {
    Impl& I = *Pimpl;
    std::scoped_lock Lock(I.JamMutex);
    JamProfile Profile;
    {
        std::scoped_lock State(I.StateMutex);
        if (I.Account) {
            Profile.DisplayName = I.Account->Name;
            Profile.AvatarUrl = I.Account->PhotoUrl;
        }
    }
    if (!I.Jam) {
        std::shared_ptr<const JamIdentity> Identity = I.InstallIdentity();
        if (!I.JamNet) {
            I.JamNet = CreateJamTransport();
        }
        I.JamPlayer = std::make_unique<EngineJamPlayer>(*I.Controller, I.Queue);
        JamClientOptions Options;
        Options.Transport = I.JamNet.get();
        Options.Player = I.JamPlayer.get();
        Options.Identity = std::move(Identity);
        Options.Profile = Profile;
        Options.Events.OnStateChanged = [&I](const JamClientSnapshot& S) { I.Bus.Publish(Events::JamChanged{S}); };
        Options.Events.OnChat = [&I](const JamChatMessage& M) { I.Bus.Publish(Events::JamChat{M}); };
        Options.Events.OnReactions = [&I](const std::vector<JamReaction>& R) { I.Bus.Publish(Events::JamReactions{R}); };
        Options.Events.OnNotice = [&I](const JamNotice& N) { I.Bus.Publish(Events::JamNoticeRaised{N}); };
        I.Jam = std::make_unique<JamClient>(std::move(Options));
        I.JamProfileName = Profile.DisplayName;
    } else if (Profile.DisplayName != I.JamProfileName) {
        I.JamProfileName = Profile.DisplayName;
        I.Jam->SetProfile(Profile);
    }
    return *I.Jam;
}

void Engine::JamAddTrack(const Track& Song) { Jam().AddToQueue(ToJamTrack(Song)); }

// --- Unrecorded Connect (v18) ---

ConnectClient& Engine::Connect() {
    Impl& I = *Pimpl;
    std::scoped_lock Lock(I.JamMutex);
    if (!I.ConnectSvc) {
        if (!I.JamNet) {
            I.JamNet = CreateJamTransport(); // the Jam's own WinHTTP session: no YouTube cookie can reach it
        }
        I.ConnectPlayer = std::make_unique<EngineConnectPlayer>(*I.Controller, I.Queue);
        I.ConnectPlayer->SetVolumeHandler([&I](const int Volume, const std::optional<bool> bMuted) {
            I.Bus.Publish(Events::ConnectVolumeRequested{.Volume = Volume, .bMuted = bMuted});
        });
        I.ConnectPlayer->SetRemoteAuthorityHandler([&I](const bool bRemotePlays) {
            // ADR-0205 + ADR-0221: another device of the group plays, so the restored song (cued at
            // start) is dropped: it can't start by accident, and the app shows the remote device's
            // track and position instead. A track already loaded here is left alone.
            if (bRemotePlays) {
                I.Controller->DropCue();
            }
            YTM_LOG(LogConnect, Info, "{}", bRemotePlays ? "Another device of the group is playing" : "No other device of the group is playing");
        });
        ConnectClientOptions Options;
        Options.Transport = I.JamNet.get();
        Options.Player = I.ConnectPlayer.get();
        Options.Identity = I.InstallIdentity();
        Options.GroupFile = ConnectGroupStore::DefaultFile();
        Options.Events.OnStateChanged = [&I](const ConnectSnapshot& S) { I.Bus.Publish(Events::ConnectChanged{S}); };
        Options.Events.OnNotice = [&I](const ConnectNotice& N) { I.Bus.Publish(Events::ConnectNoticeRaised{N}); };
        I.ConnectSvc = std::make_unique<ConnectClient>(std::move(Options));
    }
    return *I.ConnectSvc;
}

// --- Audio visualizer (v12) ---

void Engine::SetAudioSpectrumEnabled(const bool bEnabled) {
    Pimpl->Native->GetPlayer().GetAudioTap().SetEnabled(bEnabled);
}

bool Engine::GetAudioSpectrum(AudioSpectrum& Out) {
    Impl& I = *Pimpl;
    if (I.SpectrumBusy.test_and_set(std::memory_order_acquire)) {
        // Another thread is inside Analyzer right now; reading it here was a data race. Hand
        // back the last published frame instead.
        std::scoped_lock Lock(I.PublishedSpectrumMutex);
        Out = I.PublishedSpectrum;
        return Out.bLive; // the documented contract on both paths

    }
    const auto Now = std::chrono::steady_clock::now();
    const float Delta = I.LastSpectrumAt == std::chrono::steady_clock::time_point{} ? 1.0f / 60.0f : std::chrono::duration<float>(Now - I.LastSpectrumAt).count();
    I.LastSpectrumAt = Now;
    const AudioTap& Tap = I.Native->GetPlayer().GetAudioTap();
    Out = Tap.IsEnabled() ? I.Analyzer.Update(Tap, Delta) : I.Analyzer.Decay(Delta);
    Out.bPcmAvailable = I.Controller && I.Controller->IsNativeLive();
    {
        std::scoped_lock Lock(I.PublishedSpectrumMutex);
        I.PublishedSpectrum = Out;
    }
    I.SpectrumBusy.clear(std::memory_order_release);
    return Out.bLive;
}

namespace {
    /**
     * The migration's YouTube Music side (ADR-0191): searches through MusicApi (account
     * RateLimiter), writes through the Engine's mutation commands (the library follows each edit).
     */
    class EngineYtmTarget final : public IYtmTarget {
    public:
        EngineYtmTarget(Engine& InEngine, MusicApi& InApi, std::function<std::string()> InAccountKey, std::function<bool()> InSignedIn)
            : E(InEngine), Api(InApi), KeyOf(std::move(InAccountKey)), SignedIn(std::move(InSignedIn)) {}

        Result<std::vector<Track>> SearchSongs(const std::string& Query, const std::stop_token& Token) override {
            Result<Pages::SearchResults> R = Filtered(Query, "Songs", Token);
            if (!R) {
                return std::unexpected(R.error());
            }
            std::vector<Track> Out;
            for (const Shelf& S : R->Page.Shelves) {
                Out.insert(Out.end(), S.Tracks.begin(), S.Tracks.end());
            }
            return Out;
        }

        Result<std::vector<Card>> SearchAlbums(const std::string& Query, const std::stop_token& Token) override { return Cards(Query, "Albums", Token); }
        Result<std::vector<Card>> SearchArtists(const std::string& Query, const std::stop_token& Token) override { return Cards(Query, "Artists", Token); }
        Result<Album> GetAlbum(const std::string& BrowseId, const std::stop_token& Token) override { return Api.GetAlbum(BrowseId, Token); }
        Result<Artist> GetArtist(const std::string& ChannelId, const std::stop_token& Token) override { return Api.GetArtist(ChannelId, Token); }
        Result<Playlist> GetPlaylist(const std::string& PlaylistId, const std::stop_token& Token) override { return Api.GetPlaylist(PlaylistId, 20'000, Token); }

        std::vector<Track> LikedSongs() override {
            const std::shared_ptr<const LibrarySnapshot> S = E.GetLibrary();
            const Playlist* Liked = S ? S->FindPlaylist("LM") : nullptr;
            return Liked ? Liked->Tracks : std::vector<Track>{};
        }

        bool LikedSongsComplete() override {
            const std::shared_ptr<const LibrarySnapshot> S = E.GetLibrary();
            const Playlist* Liked = S ? S->FindPlaylist("LM") : nullptr;
            return Liked && IsWholePlaylist(*Liked);
        }

        std::vector<Playlist> OwnedPlaylists() override {
            std::vector<Playlist> Out;
            if (const std::shared_ptr<const LibrarySnapshot> S = E.GetLibrary()) {
                for (const Playlist& P : S->Playlists) {
                    if (P.bOwned && P.Id != "LM") {
                        Out.push_back(P);
                    }
                }
            }
            return Out;
        }

        bool IsSignedIn() override { return SignedIn(); }

        Result<void> RefreshLibrary(const std::stop_token& Token) override {
            Result<int> R = AwaitCompletion::WaitUnlessStopped<int>(Token, [this](Completion<int> Done) { E.SyncLibrary(std::move(Done)); });
            return R ? Result<void>{} : Result<void>(std::unexpected(R.error()));
        }

        std::string AccountKey() override { return KeyOf(); }

        Result<void> SetLiked(const std::string& VideoId, const bool bLiked, const std::stop_token&) override {
            return AwaitCompletion::Wait<void>([&](Completion<void> Done) { E.RateTrack(VideoId, bLiked ? LikeStatus::Like : LikeStatus::Indifferent, std::move(Done)); });
        }

        Result<std::string> CreatePlaylist(const std::string& Title, const std::string& Description, const std::vector<std::string>& VideoIds,
                                           const std::stop_token&) override {
            return AwaitCompletion::Wait<std::string>([&](Completion<std::string> Done) { E.CreatePlaylist(Title, Description, "PRIVATE", VideoIds, std::move(Done)); });
        }

        Result<void> AddToPlaylist(const std::string& PlaylistId, const std::vector<std::string>& VideoIds, const std::stop_token&) override {
            std::vector<PlaylistEdit> Edits;
            for (const std::string& Id : VideoIds) {
                Edits.push_back({.Action = PlaylistEdit::Kind::AddVideo, .VideoId = Id});
            }
            return AwaitCompletion::Wait<void>([&](Completion<void> Done) { E.EditPlaylist(PlaylistId, Edits, std::move(Done)); });
        }

        Result<void> RemoveFromPlaylist(const std::string& PlaylistId, const std::vector<Track>& Entries, const std::stop_token&) override {
            std::vector<PlaylistEdit> Edits;
            for (const Track& T : Entries) {
                Edits.push_back({.Action = PlaylistEdit::Kind::RemoveVideo, .VideoId = T.VideoId, .SetVideoId = T.SetVideoId});
            }
            return AwaitCompletion::Wait<void>([&](Completion<void> Done) { E.EditPlaylist(PlaylistId, Edits, std::move(Done)); });
        }

        Result<void> SaveAlbum(const std::string& AudioPlaylistId, const std::string& AlbumBrowseId, const std::stop_token&) override {
            return AwaitCompletion::Wait<void>([&](Completion<void> Done) { E.RatePlaylist(AudioPlaylistId, LikeStatus::Like, std::move(Done), AlbumBrowseId); });
        }

        Result<void> Subscribe(const std::string& ChannelId, const std::string& Params, const std::stop_token&) override {
            return AwaitCompletion::Wait<void>([&](Completion<void> Done) { E.SetSubscribed(ChannelId, true, std::move(Done), Params); });
        }

    private:
        /**
         * A search filtered by the chip whose label is Label. The chip's params come from YouTube
         * Music itself (learned from the first unfiltered search, then reused): never hardcoded.
         * Without such a chip (another UI language) the unfiltered results are used.
         */
        Result<Pages::SearchResults> Filtered(const std::string& Query, const std::string& Label, const std::stop_token& Token) {
            std::string Params;
            {
                std::scoped_lock Lock(ChipMutex);
                if (const auto It = ChipParams.find(Label); It != ChipParams.end()) {
                    Params = It->second;
                }
            }
            if (Params.empty()) {
                Result<Pages::SearchResults> Plain = Api.Search(Query, {}, Token);
                if (!Plain) {
                    return Plain;
                }
                std::scoped_lock Lock(ChipMutex);
                for (const auto& [Name, ChipParam] : Plain->Page.Chips) {
                    ChipParams.try_emplace(Name, ChipParam);
                }
                const auto It = ChipParams.find(Label);
                if (It == ChipParams.end()) {
                    return Plain;
                }
                Params = It->second;
            }
            return Api.Search(Query, Params, Token);
        }

        Result<std::vector<Card>> Cards(const std::string& Query, const std::string& Label, const std::stop_token& Token) {
            Result<Pages::SearchResults> R = Filtered(Query, Label, Token);
            if (!R) {
                return std::unexpected(R.error());
            }
            std::vector<Card> Out;
            if (R->TopResult) {
                Out.push_back(*R->TopResult);
            }
            for (const Shelf& S : R->Page.Shelves) {
                Out.insert(Out.end(), S.Cards.begin(), S.Cards.end());
            }
            return Out;
        }

        Engine& E;
        MusicApi& Api;
        std::function<std::string()> KeyOf;
        std::function<bool()> SignedIn;
        std::mutex ChipMutex;
        std::map<std::string, std::string> ChipParams;
    };
} // namespace

MigrationService& Engine::Migration() {
    Impl& I = *Pimpl;
    std::scoped_lock Lock(I.MigrationMutex);
    if (!I.MigrationSvc) {
        I.MigrationTarget = std::make_unique<EngineYtmTarget>(
            *this, I.Api,
            [&I] {
                std::scoped_lock State(I.StateMutex);
                return "account" + I.BoundSuffix;
            },
            [&I] { return I.InnerTube.HasSession(); });
        MigrationServiceOptions Options;
        Options.Directory = Paths::GetDataDir() / "migration";
        Options.Ytm = I.MigrationTarget.get();
        Options.SpotifySend = [&I](const HttpRequest& Request, const std::stop_token& Token) { return I.Http.Send(Request, Token); };
        Options.OnChanged = [&I](const MigrationSnapshot& S) { I.Bus.Publish(Events::MigrationChanged{S}); };
        I.MigrationSvc = std::make_unique<MigrationService>(std::move(Options));
    }
    return *I.MigrationSvc;
}
} // namespace unsignedhx
