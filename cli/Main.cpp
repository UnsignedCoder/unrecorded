#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include <thread>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/Audio/SpectrumAnalyzer.h"
#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/DevTools/FixtureScrubber.h"
#include "engine/Public/History/HistoryBackfill.h"
#include "engine/Public/History/HistoryRecorder.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/Lyrics/LrclibProvider.h"
#include "engine/Public/Lyrics/LyricsService.h"
#include "engine/Public/Lyrics/YtmPlainProvider.h"
#include "engine/Public/Lyrics/YtmTimedProvider.h"

using nlohmann::json;
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Playback/BackendPolicy.h"
#include "engine/Public/Playback/FallbackBackend.h"
#include "engine/Public/Playback/NativeBackend.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Playback/PlaybackReporter.h"
#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "engine/Public/Queue/QueueModel.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "engine/Public/Stream/StreamResolver.h"
#include "engine/Public/Stream/StreamSource.h"

#if defined(_WIN32)
#include <conio.h>
#endif

namespace {
    /** @brief True when a key press is waiting on the console (Windows only; elsewhere playback has no keys). */
    bool KeyWaiting() {
#if defined(_WIN32)
        return _kbhit() != 0;
#else
        return false;
#endif
    }

    /** @brief Reads one key press (call only after KeyWaiting()). */
    int ReadKey() {
#if defined(_WIN32)
        return _getch();
#else
        return -1;
#endif
    }
} // namespace

namespace unsignedhx {
    /** @brief `ytm-cli jam-client` (cli/JamClientCommand.cpp). */
    int RunJamClientCommand(const std::vector<std::string_view>& Argv);
    /** @brief `ytm-cli connect-client` (cli/ConnectClientCommand.cpp). */
    int RunConnectClientCommand(const std::vector<std::string_view>& Argv);
} // namespace unsignedhx

using namespace unsignedhx;

namespace {
    /**
     * Everything a networked subcommand needs, wired the same way the app wires it.
     * Loads stored session cookies if present.
     */
    struct CliSession {
        HttpClient Http{DefaultUserAgent};
        ContextBootstrap Bootstrap{Http, Paths::GetCacheDir() / "innertube_context.json"};
        InnerTubeClient InnerTube{Http, Bootstrap};
        CredentialStore Credentials{Paths::GetNoBackupDir() / "cookies.bin"};

        CliSession() {
            if (Result<CookieJar> Jar = Credentials.Load(); Jar) {
                InnerTube.SetCookies(std::move(*Jar));
            } else if (Jar.error().Code != ErrorCode::NotSignedIn) {
                std::fprintf(stderr, "warning: stored session unusable: %s\n", Jar.error().ToString().c_str());
            }
        }
    };

    /** The native stream stack (sandbox + solver + resolver), built only by the commands that need it. */
    struct StreamStack {
        /** Out-of-process JS sandbox next to the executable. */
        JsSandbox Sandbox{JsSandbox::DefaultExePath()};
        /** sig/n solver; preprocessed players cached under cache/player. */
        CipherSolver Solver{Sandbox, CipherSolver::DefaultSolverDir(), Paths::GetCacheDir() / "player"};
        /** videoId -> stream URL. */
        StreamResolver Resolver;

        explicit StreamStack(CliSession& Session) : Resolver(Session.Http, Session.InnerTube, Solver, Paths::GetCacheDir() / "player") {}
    };

    /** @brief Parses "normal" / "low" / "high"; anything else is Auto. */
    AudioQuality ParseQuality(std::string_view Text) {
        if (Text == "high") {
            return AudioQuality::High;
        }
        if (Text == "normal") {
            return AudioQuality::Normal;
        }
        if (Text == "low") {
            return AudioQuality::Low;
        }
        return AudioQuality::Auto;
    }

    /** @brief Host part of a URL. The full stream URL is bound to this client, so it is not printed. */
    std::string HostOf(const std::string& Url) {
        const std::size_t Start = Url.find("://");
        if (Start == std::string::npos) {
            return {};
        }
        const std::size_t End = Url.find('/', Start + 3);
        return Url.substr(Start + 3, End == std::string::npos ? std::string::npos : End - Start - 3);
    }

    int Fail(const Error& Err) {
        std::fprintf(stderr, "error: %s\n", Err.ToString().c_str());
        return 1;
    }

    /** The visualizer's 32 bands as a line of characters, low to high (`--spectrum`). */
    std::string SpectrumBars(const AudioSpectrum& Spectrum) {
        static constexpr std::string_view Ramp = " .:-=+*#%@";
        std::string Line;
        for (const float Band : Spectrum.Bands) {
            Line += Ramp[std::min<std::size_t>(Ramp.size() - 1, static_cast<std::size_t>(Band * static_cast<float>(Ramp.size())))];
        }
        return "[" + Line + "]";
    }

    std::string ReadFile(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    int SaveSession(CliSession& Session, CookieJar Jar) {
        if (const Result<void> Saved = Session.Credentials.Save(Jar); !Saved) {
            return Fail(Saved.error());
        }
        Session.InnerTube.SetCookies(std::move(Jar));
        AccountManager Accounts(Session.InnerTube);
        const Result<AccountInfo> Info = Accounts.FetchAccount();
        if (!Info) {
            return Fail(Info.error());
        }
        std::printf("Signed in as %s %s (premium: %s)\n", Info->Name.c_str(), Info->Handle.c_str(), Info->bIsPremium ? "yes" : "no");
        return 0;
    }

    void PrintUsage() {
        std::printf("usage: ytm-cli <command> [args]\n"
                    "  version                         print the engine version\n"
                    "  paths                           resolve and create the data/cache/log folders\n"
                    "  login [--add-account]           sign in with Google in a secure window (--add-account: add another Google account)\n"
                    "  login-import <cookies.txt>      import a Netscape cookies.txt export instead\n"
                    "  logout                          delete the stored session and login profile\n"
                    "  whoami [authuser [pageid]]      show the signed-in account and Premium status (as another identity: read only)\n"
                    "  accounts [--set-default <authuser>[:<pageid>] | --clear-default]\n"
                    "                                  list the session's Google and brand accounts (one request),\n"
                    "                                  with their stable key and the default; or set/clear the default\n"
                    "  browse home|explore|charts [CC]|moods|library|history|liked\n"
                    "  browse playlist|album|artist|search|next <id-or-query>\n"
                    "                                  fetch + parse a page, print canonical JSON\n"
                    "  raw <endpoint> <json-body>    POST to an InnerTube endpoint, print the JSON\n"
                    "  record <endpoint> <json> <name> save a raw response to local/fixtures/<name>.json\n"
                    "  lyrics [--no-lrclib] [--refresh] <videoId>\n"
                    "                                  lyrics through the provider chain: source, synced, timed lines\n"
                    "  record-as android_music <endpoint> <json> <name>\n"
                    "                                  one request as another client, saved to local/fixtures/<name>.json\n"
                    "  scrub <in.json> <out.json> [identity...]\n"
                    "                                  scrub personal data from a recorded fixture; each\n"
                    "                                  identity (name, handle, channel id) is also removed\n"
                    "  history-import [--status] [--db <file>] [--max-pages N]\n"
                    "                                  one-time import of YouTube Music history (5.9.6)\n"
                    "  devices                         list audio output devices (* = default)\n"
                    "  play-file <file.m4a> [volume] [--spectrum]\n"
                    "                                  play a local MP4/AAC file through the engine\n"
                    "                                  (--spectrum: print the visualizer's bands)\n"
                    "  resolve <videoId> [auto|normal|low|high]  resolve a playable stream (no audio)\n"
                    "  record-player                   save the current player + solver outputs to local/fixtures (3.2.5)\n"
                    "  canary [videoId]                stream health check: resolve, fetch the head + a deep range\n"
                    "  play [--volume v] [--exclusive] [--native|--fallback] [--spectrum] <videoId...>\n"
                    "                                  play tracks (backend chosen like the app); keys: space pause,\n"
                    "                                  left/right seek 10 s, n next, p previous, q quit\n"
                    "  connect-client --server <url|eu-1|us-1> [--pair [--approve] | --join CODE] [--play id] ...\n"
                    "                                  a headless Unrecorded Connect device (silent player; docs/jam/CONNECT.md)\n");
    }
} // namespace

/**
 * ytm-cli entry point.
 *
 * Each subcommand drives one engine subsystem with no UI. Subcommands are added as
 * their phase lands (browse: P2, resolve: P3, play: P4, jam-client: P10).
 *
 * @see docs/TESTING.md
 */
int main(int ArgCount, char** Args) {
    HardenProcess();
    const std::vector<std::string_view> Argv(Args, Args + ArgCount);
    const std::string_view Command = Argv.size() > 1 ? Argv[1] : std::string_view("help");

    if (Command == "version") {
        std::printf("ytm-cli %s\n", BuildVersion);
        return 0;
    }
    if (Command == "help" || Command == "--help") {
        PrintUsage();
        return 0;
    }

    if (const Result<void> Init = Paths::Initialise(); !Init) {
        return Fail(Init.error());
    }
    Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());

    if (Command == "jam-client") {
        return RunJamClientCommand(Argv);
    }
    if (Command == "connect-client") {
        return RunConnectClientCommand(Argv);
    }
    if (Command == "paths") {
        std::printf("data:     %s\nlocal:    %s\nlogs:     %s\ncache:    %s\nsettings: %s\n", FsNoThrow::ToUtf8(Paths::GetDataDir()).c_str(),
                    FsNoThrow::ToUtf8(Paths::GetLocalDir()).c_str(), FsNoThrow::ToUtf8(Paths::GetLogsDir()).c_str(), FsNoThrow::ToUtf8(Paths::GetCacheDir()).c_str(),
                    FsNoThrow::ToUtf8(Paths::GetSettingsFile()).c_str());
        return 0;
    }

    if (Command == "devices") {
        for (const OutputDevice& D : ListOutputDevices()) {
            std::printf("%s %s\n    id: %s\n", D.bIsDefault ? "*" : " ", D.Name.c_str(), D.Id.c_str());
        }
        return 0;
    }
    if (Command == "play-file" && Argv.size() >= 3) {
        auto Decoder = CreatePlatformDecoder(std::make_shared<FileByteSource>(std::string(Argv[2])));
        if (!Decoder) {
            return Fail(Decoder.error());
        }
        // `--spectrum` anywhere after the file: print the visualizer's bands (the audio tap, v12).
        const bool bSpectrum = std::find(Argv.begin() + 3, Argv.end(), std::string_view("--spectrum")) != Argv.end();
        Player P;
        if (Argv.size() >= 4 && Argv[3] != "--spectrum") {
            P.SetVolume(std::stof(std::string(Argv[3])));
        }
        if (const Result<void> Loaded = P.Load(std::move(*Decoder)); !Loaded) {
            return Fail(Loaded.error());
        }
        P.GetAudioTap().SetEnabled(bSpectrum);
        SpectrumAnalyzer Analyzer;
        P.Play();
        std::printf("Playing %s (%lld s). Ctrl+C to stop.\n", std::string(Argv[2]).c_str(), static_cast<long long>(P.GetDuration().count() / 1000));
        while (P.GetState() == PlayerState::Playing || P.GetState() == PlayerState::Buffering) {
            std::printf("\r  %5.1f s", static_cast<double>(P.GetPosition().count()) / 1000.0);
            if (bSpectrum) {
                const AudioSpectrum& S = Analyzer.Update(P.GetAudioTap(), 0.25f);
                std::printf("  %s rms %.2f peak %.2f%s", SpectrumBars(S).c_str(), S.Rms, S.Peak, S.Beat > 0.5f ? " BEAT" : "     ");
            }
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds{250});
        }
        std::printf("\n%s (underruns: %llu)\n", PlayerStateName(P.GetState()), static_cast<unsigned long long>(P.GetUnderrunCount()));
        return P.GetState() == PlayerState::Ended ? 0 : 1;
    }
    if (Command == "scrub" && Argv.size() >= 4) {
        Result<nlohmann::json> Doc = ParseJson(ReadFile(std::string(Argv[2])));
        if (!Doc) {
            return Fail(Doc.error());
        }
        FixtureScrubber Scrubber;
        // A capture without the account header (a library page, a playlist) never shows the
        // scrubber who the user is; the caller names them so titles like "<name>'s Mix" go too.
        for (std::size_t I = 4; I < Argv.size(); ++I) {
            Scrubber.AddIdentityString(std::string(Argv[I]));
        }
        Scrubber.Scrub(*Doc);
        std::ofstream(std::string(Argv[3]), std::ios::binary) << Doc->dump(2);
        std::printf("scrubbed -> %s (review the diff before committing)\n", std::string(Argv[3]).c_str());
        return 0;
    }

    CliSession Session;

    if (Command == "login") {
        // `login --add-account` adds another Google account to the signed-in profile (1.7.3).
        const bool bAdd = Argv.size() > 2 && Argv[2] == "--add-account";
        Result<CookieJar> Jar = RunInteractiveLogin(LoginOptions{.ProfileDirectory = Paths::GetLocalDir() / "webview2-login",
                                                                 .Title = bAdd ? "Add a Google account" : "Sign in to YouTube Music",
                                                                 .bAddAccount = bAdd});
        if (!Jar) {
            return Fail(Jar.error());
        }
        return SaveSession(Session, std::move(*Jar));
    }
    if (Command == "login-import" && Argv.size() == 3) {
        const auto Now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        Result<CookieJar> Jar = CookieJar::ParseNetscapeFile(ReadFile(std::string(Argv[2])), Now);
        if (!Jar) {
            return Fail(Jar.error());
        }
        if (!Jar->HasSignedInSession()) {
            return Fail(Error{ErrorCode::NotSignedIn, "the file has no signed-in YouTube session (SAPISID + SID missing)"});
        }
        return SaveSession(Session, std::move(*Jar));
    }
    if (Command == "logout") {
        if (const Result<void> Cleared = Session.Credentials.Clear(); !Cleared) {
            return Fail(Cleared.error());
        }
        Session.Bootstrap.Invalidate();
        if (const Result<void> Wiped = DeleteLoginProfile(Paths::GetLocalDir() / "webview2-login"); !Wiped) {
            std::printf("Signed out: stored session deleted, but the WebView2 login profile is still on disk.\n");
            return Fail(Wiped.error());
        }
        std::printf("Signed out: stored session and login profile deleted.\n");
        return 0;
    }
    if (Command == "accounts") {
        // v13: the default account lives in settings.json as an account key (a hash, never a raw id).
        const bool bClear = Argv.size() >= 3 && Argv[2] == "--clear-default";
        const bool bSet = Argv.size() >= 4 && Argv[2] == "--set-default";
        if (Argv.size() >= 3 && !bClear && !bSet) {
            PrintUsage();
            return 2;
        }
        Settings Store;
        (void)Store.Load(Paths::GetSettingsFile());
        if (bClear) {
            Store.Set("account.default_key", std::string());
            if (const Result<void> Saved = Store.Save(); !Saved) {
                return Fail(Saved.error());
            }
            std::printf("Default account cleared.\n");
            return 0;
        }
        std::optional<AccountIdentity> Wanted;
        if (bSet) {
            const std::string Spec(Argv[3]);
            const std::size_t Colon = Spec.find(':');
            const Result<AccountIdentity> As = AccountIdentity::Make(std::atoi(Spec.substr(0, Colon).c_str()), Colon == std::string::npos ? std::string() : Spec.substr(Colon + 1));
            if (!As || Spec.empty() || !std::isdigit(static_cast<unsigned char>(Spec[0]))) {
                return Fail(As ? Error{ErrorCode::InvalidArgument, "expected <authuser>[:<pageid>]"} : As.error());
            }
            Wanted = *As;
        }
        AccountManager Accounts(Session.InnerTube);
        const auto List = Accounts.FetchAccountsList();
        if (!List) {
            return Fail(List.error());
        }
        if (Wanted) {
            const auto Row = std::ranges::find_if(*List, [&Wanted](const AccountListEntry& E) { return E.Identity == *Wanted; });
            if (Row == List->end() || Row->AccountKey.empty()) {
                return Fail(Error{ErrorCode::NotFound, Row == List->end() ? "that identity is not in the session" : "that account has no stable key"});
            }
            Store.Set("account.default_key", Row->AccountKey);
            if (const Result<void> Saved = Store.Save(); !Saved) {
                return Fail(Saved.error());
            }
            std::printf("Default account: %s (key %s). Takes effect at the next start of the app.\n", Row->Name.c_str(), Row->AccountKey.c_str());
            return 0;
        }
        const std::string DefaultKey = Store.Get<std::string>("account.default_key", "");
        for (const AccountListEntry& Entry : *List) {
            const bool bDefault = !DefaultKey.empty() && Entry.AccountKey == DefaultKey;
            std::printf("%s%s authuser=%d %-6s key=%-16s %s %s%s\n", Entry.bSelected ? "*" : " ", bDefault ? "D" : " ", Entry.Identity.AuthUser,
                        Entry.Identity.IsBrand() ? "brand" : "google", Entry.AccountKey.empty() ? "-" : Entry.AccountKey.c_str(), Entry.Name.c_str(),
                        Entry.Handle.c_str(), Entry.Identity.IsBrand() ? (" pageid=" + Entry.Identity.PageId).c_str() : "");
        }
        std::printf("(* = active, D = default%s)\n", DefaultKey.empty() ? ", none set" : "");
        std::printf("requests: %llu\n", static_cast<unsigned long long>(Session.InnerTube.GetRequestCount()));
        return 0;
    }
    if (Command == "whoami") {
        if (Argv.size() >= 3) {
            const int AuthUser = std::atoi(std::string(Argv[2]).c_str());
            const Result<AccountIdentity> As = AccountIdentity::Make(AuthUser, Argv.size() >= 4 ? std::string(Argv[3]) : std::string());
            if (!As) {
                return Fail(As.error());
            }
            Session.InnerTube.SetIdentity(*As); // this process only; nothing is persisted
        }
        AccountManager Accounts(Session.InnerTube);
        const Result<AccountInfo> Info = Accounts.FetchAccount();
        if (!Info) {
            return Fail(Info.error());
        }
        std::printf("name:    %s\nhandle:  %s\npremium: %s\n", Info->Name.c_str(), Info->Handle.c_str(), Info->bIsPremium ? "true" : "false");
        return 0;
    }
    if (Command == "history-import") {
        // 5.9.6: the one-time FEmusic_history import. Defaults to the real listening.db (where it
        // then counts as done for the app too); --db points it at a scratch file.
        std::filesystem::path Db = Paths::GetDataDir() / "listening.db";
        int MaxPages = HistoryBackfill::HardPageCap;
        bool bStatusOnly = false;
        for (std::size_t I = 2; I < Argv.size(); ++I) {
            if (Argv[I] == "--status") {
                bStatusOnly = true;
            } else if (Argv[I] == "--db" && I + 1 < Argv.size()) {
                Db = std::filesystem::path(std::string(Argv[++I]));
            } else if (Argv[I] == "--max-pages" && I + 1 < Argv.size()) {
                MaxPages = std::atoi(std::string(Argv[++I]).c_str());
            } else {
                PrintUsage();
                return 2;
            }
        }
        auto History = HistoryRecorder::Open(Db, BuildVersion);
        if (!History) {
            return Fail(History.error());
        }
        const auto Print = [](const BackfillProgress& P) {
            const char* State = P.State == BackfillState::Done ? "done" : P.State == BackfillState::InProgress ? "in progress" : "not started";
            std::printf("state: %s\npages: %d\nrows:  %d%s\n", State, P.PagesFetched, P.RowsImported, P.bHitPageCap ? "\n(stopped at the page cap)" : "");
        };
        if (bStatusOnly) {
            Print((*History)->GetBackfillProgress());
            return 0;
        }
        if (!Session.InnerTube.HasSession()) {
            return Fail(Error{ErrorCode::NotSignedIn, "run ytm-cli login first"});
        }
        MusicApi Api(Session.InnerTube);
        HistoryBackfill Backfill(**History, HistoryBackfill::FromMusicApi(Api), MaxPages);
        const auto Done = Backfill.Run();
        if (!Done) {
            return Fail(Done.error());
        }
        Print(*Done);
        std::printf("requests: %llu\n", static_cast<unsigned long long>(Session.InnerTube.GetRequestCount()));
        return 0;
    }
    if (Command == "browse" && Argv.size() >= 3) {
        MusicApi Api(Session.InnerTube);
        const std::string What(Argv[2]);
        const std::string Arg = Argv.size() >= 4 ? std::string(Argv[3]) : std::string();
        json Out;
        const auto Emit = [&](const auto& R) -> int {
            if (!R) {
                return Fail(R.error());
            }
            std::printf("%s\n", ToJson(*R).dump(2).c_str());
            return 0;
        };
        if (What == "home") { return Emit(Api.GetShelfPage(Pages::BrowseIds::Home)); }
        if (What == "explore") { return Emit(Api.GetShelfPage(Pages::BrowseIds::Explore)); }
        if (What == "charts") { return Emit(Arg.empty() ? Api.GetShelfPage(Pages::BrowseIds::Charts) : Api.GetCharts(Arg)); }
        if (What == "moods") { return Emit(Api.GetShelfPage(Pages::BrowseIds::MoodsAndGenres)); }
        if (What == "library") { return Emit(Api.GetShelfPage(Pages::BrowseIds::LibraryPlaylists)); }
        if (What == "history") { return Emit(Api.GetShelfPage(Pages::BrowseIds::History)); }
        if (What == "liked") { return Emit(Api.GetPlaylist("LM", 200)); }
        if (What == "playlist" && !Arg.empty()) { return Emit(Api.GetPlaylist(Arg, 200)); }
        if (What == "album" && !Arg.empty()) { return Emit(Api.GetAlbum(Arg)); }
        if (What == "artist" && !Arg.empty()) { return Emit(Api.GetArtist(Arg)); }
        if (What == "search" && !Arg.empty()) {
            const auto R = Api.Search(Arg);
            if (!R) { return Fail(R.error()); }
            json Doc = {{"page", ToJson(R->Page)}};
            if (R->TopResult) { Doc["top_result"] = ToJson(*R->TopResult); }
            std::printf("%s\n", Doc.dump(2).c_str());
            return 0;
        }
        if (What == "next" && !Arg.empty()) {
            const auto R = Api.GetWatchNext(Arg);
            if (!R) { return Fail(R.error()); }
            json Queue = json::array();
            for (const Track& T : R->Queue) { Queue.push_back(ToJson(T)); }
            std::printf("%s\n", json({{"queue", Queue}, {"lyrics_browse_id", R->LyricsBrowseId}, {"related_browse_id", R->RelatedBrowseId},
                                       {"playlist_id", R->PlaylistId}}).dump(2).c_str());
            return 0;
        }
        PrintUsage();
        return 1;
    }
    if (Command == "resolve" && Argv.size() >= 3) {
        StreamStack Stack(Session);
        const auto Started = std::chrono::steady_clock::now();
        const Result<ResolvedStream> Stream = Stack.Resolver.Resolve(std::string(Argv[2]), ParseQuality(Argv.size() >= 4 ? Argv[3] : ""));
        if (!Stream) {
            return Fail(Stream.error());
        }
        const auto Took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Started);
        const auto Now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        const std::string Loudness = Stream->LoudnessDb ? std::format("{:.2f} dB", *Stream->LoudnessDb) : std::string("n/a");
        std::printf("itag:     %d (%s)\nbytes:    %llu\nexpires:  in %lld min\nloudness: %s\nhost:     %s\nresolved: %lld ms\n", Stream->Itag,
                    Stream->MimeType.c_str(), static_cast<unsigned long long>(Stream->ContentLength),
                    static_cast<long long>(Stream->ExpiresAtUnix ? (Stream->ExpiresAtUnix - Now) / 60 : 0), Loudness.c_str(), HostOf(Stream->Url).c_str(),
                    static_cast<long long>(Took.count()));
        return 0;
    }
    if (Command == "record-player") {
        // 3.2.5: capture the current player and solver outputs for the offline regression test.
        // base.js is Google's code: it only ever goes to the gitignored local/ folder.
        StreamStack Stack(Session);
        const Result<InnerTubeConfig> Config = Session.InnerTube.GetConfig();
        if (!Config) {
            return Fail(Config.error());
        }
        if (!Config->PlayerJsUrl.starts_with("/s/player/")) {
            return Fail(Error{ErrorCode::ParseError, "unexpected player JS path"});
        }
        const Result<HttpResponse> Js = Session.Http.Send(HttpRequest{.Url = "https://music.youtube.com" + Config->PlayerJsUrl, .MaxResponseBytes = 16 * 1024 * 1024});
        if (!Js || Js->Status != 200) {
            return Fail(Js ? Error{ErrorCode::HttpError, "base.js download failed", static_cast<int>(Js->Status)} : Js.error());
        }
        if (const Result<void> Prepared = Stack.Solver.PreparePlayer(Config->PlayerId, Js->Body); !Prepared) {
            return Fail(Prepared.error());
        }
        // Deterministic synthetic challenges in the shapes YouTube uses (sig ~100-110, n ~16 chars).
        constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        const auto Make = [&](std::size_t Length, std::size_t Seed) {
            std::string Out;
            for (std::size_t I = 0; I < Length; ++I) {
                Out += Alphabet[(I * 7 + Seed * 13 + I * I) % Alphabet.size()];
            }
            return Out;
        };
        const std::vector<std::string> Sig = {Make(104, 1), Make(108, 2), Make(110, 3)};
        const std::vector<std::string> N = {Make(16, 4), Make(15, 5), Make(18, 6)};
        const Result<CipherSolver::Solutions> Solved = Stack.Solver.Solve(Sig, N);
        if (!Solved) {
            return Fail(Solved.error());
        }
        json Pairs = {{"player", Config->PlayerId}, {"sig", json::object()}, {"n", json::object()}};
        for (const auto& [In, Out] : Solved->Sig) { Pairs["sig"][In] = Out; }
        for (const auto& [In, Out] : Solved->N) { Pairs["n"][In] = Out; }
        const std::filesystem::path Dir = std::filesystem::current_path() / "local" / "fixtures";
        std::filesystem::create_directories(Dir);
        std::ofstream(Dir / ("base_" + Config->PlayerId + ".js"), std::ios::binary) << Js->Body;
        std::ofstream(Dir / ("base_" + Config->PlayerId + ".pairs.json"), std::ios::binary) << Pairs.dump(2);
        std::printf("recorded player %s (%zu bytes, %zu sig + %zu n pairs) -> %s\n", Config->PlayerId.c_str(), Js->Body.size(), Solved->Sig.size(),
                    Solved->N.size(), FsNoThrow::ToUtf8(Dir).c_str());
        return 0;
    }
    if (Command == "canary") {
        StreamStack Stack(Session);
        const Result<CanaryReport> Report = RunStreamCanary(Stack.Resolver, Session.Http, Argv.size() >= 3 ? std::string(Argv[2]) : std::string(CanaryVideoId));
        if (!Report) {
            std::printf("canary: FAIL (%s) -> the app would switch to the fallback player\n", Report.error().ToString().c_str());
            return 2;
        }
        std::printf("canary: OK (itag %d, resolve %lld ms, first bytes %lld ms)\n", Report->Stream.Itag, static_cast<long long>(Report->ResolveTime.count()),
                    static_cast<long long>(Report->FirstBytesTime.count()));
        return 0;
    }
    if (Command == "play" && Argv.size() >= 3) {
        // Flags: --volume <0..1>, --native / --fallback (force a backend). Then video ids.
        float Volume = 1.0f;
        std::optional<BackendChoice> Forced;
        bool bExclusive = false;
        bool bSpectrum = false;
        std::size_t FirstId = 2;
        while (FirstId < Argv.size() && Argv[FirstId].starts_with("--")) {
            if (Argv[FirstId] == "--volume" && FirstId + 1 < Argv.size()) {
                Volume = std::clamp(std::stof(std::string(Argv[FirstId + 1])), 0.0f, 1.0f);
                FirstId += 2;
            } else if (Argv[FirstId] == "--exclusive") {
                bExclusive = true;
                ++FirstId;
            } else if (Argv[FirstId] == "--native") {
                Forced = BackendChoice::Native;
                ++FirstId;
            } else if (Argv[FirstId] == "--fallback") {
                Forced = BackendChoice::Fallback;
                ++FirstId;
            } else if (Argv[FirstId] == "--spectrum") {
                bSpectrum = true;
                ++FirstId;
            } else {
                PrintUsage();
                return 1;
            }
        }
        StreamStack Stack(Session);

        // Startup decision (3.7): the same policy the app uses.
        BackendDecision Decision;
        if (Forced) {
            Decision = {*Forced, "forced on the command line", false};
        } else {
            BackendInputs Inputs{.bSignedIn = Session.InnerTube.HasSession()};
            if (Inputs.bSignedIn) {
                AccountManager Accounts(Session.InnerTube);
                if (const Result<AccountInfo> Info = Accounts.FetchAccount(); Info) {
                    Inputs.bPremium = Info->bIsPremium;
                }
            }
            if (ChooseBackend(Inputs).Choice == BackendChoice::Native) {
                if (Result<CanaryReport> Canary = RunStreamCanary(Stack.Resolver, Session.Http); !Canary) {
                    Inputs.CanaryError = Canary.error();
                }
            }
            Decision = ChooseBackend(Inputs);
        }
        std::printf("backend: %s (%s)\n", Decision.Choice == BackendChoice::Native ? "native" : "fallback", Decision.Reason.c_str());
        if (Decision.bShowBanner) {
            std::printf("!! Playing through YouTube's own player because native streaming is broken right now.\n");
        }
        if (Decision.Choice == BackendChoice::Native && !Session.InnerTube.HasSession()) {
            std::printf("note: signed out. YouTube serves only about the first minute of each track without a\n"
                        "      PoToken; sign in with Premium for full playback (ADR-0017).\n");
        }

        NativeBackend Native(Stack.Resolver, Session.Http, PlayerOptions{.bExclusive = bExclusive});
        // 4.9: native plays are reported to YouTube (signed in only; SendStatsPing sends
        // nothing otherwise). The fallback's own YouTube player reports for itself.
        PlaybackReporter Reporter([&Session](const std::string& Url) { return Session.InnerTube.SendStatsPing(Url); });
        std::unique_ptr<FallbackBackend> Fallback;
        // The fallback starts on first use; it shares the login window's profile (3.8.4).
        const auto GetFallback = [&]() -> IPlaybackBackend* {
            if (!Fallback) {
                auto Created = std::make_unique<FallbackBackend>(FallbackOptions{.ProfileDirectory = Paths::GetLocalDir() / "webview2-login"});
                if (const Result<void> Started = Created->Start(); !Started) {
                    std::fprintf(stderr, "  fallback player unavailable: %s\n", Started.error().ToString().c_str());
                    return nullptr;
                }
                Fallback = std::move(Created);
            }
            return Fallback.get();
        };
        // Encrypted audio cache + prefetch of the next two tracks (5.6).
        std::unique_ptr<AudioCacheManager> Cache;
        if (auto Created = AudioCacheManager::Create(Paths::GetAudioCacheDir(), Paths::GetNoBackupDir() / "audio_cache_key.bin", 2ull * 1024 * 1024 * 1024);
            Created) {
            Cache = std::move(*Created);
        } else {
            std::fprintf(stderr, "warning: audio cache unavailable: %s\n", Created.error().ToString().c_str());
        }
        NetworkMonitor Network;
        QueueModel Queue;
        std::vector<Track> Tracks;
        for (std::size_t I = FirstId; I < Argv.size(); ++I) {
            Tracks.push_back(Track{.VideoId = std::string(Argv[I]), .Title = std::string(Argv[I])});
        }
        Queue.SetQueue(Tracks, 0, QueueContext{});

        PlaybackController Controller(Queue, PlaybackController::Dependencies{
                                                 .Native = &Native,
                                                 .GetFallback = GetFallback,
                                                 .Choice = Decision.Choice,
                                                 .Cache = Cache.get(),
                                                 .Reporter = &Reporter,
                                                 .IsOnline = [&Network] { return Network.IsOnline(); },
                                                 // Signed out, googlevideo cuts streams off after ~1 min (ADR-0017),
                                                 // so a whole-track download can't succeed: don't prefetch.
                                                 .Download = Session.InnerTube.HasSession()
                                                     ? PlaybackController::DownloadFn([&Stack, &Session](const std::string& Id, const std::stop_token& Token) {
                                                           return DownloadStream(Stack.Resolver, Session.Http, Id, Token);
                                                       })
                                                     : PlaybackController::DownloadFn{},
                                             });
        Controller.SetVolume(Volume);
        Native.GetPlayer().GetAudioTap().SetEnabled(bSpectrum);
        SpectrumAnalyzer Analyzer;
        Controller.PlayCurrent();

        // Wait for the first load, then follow the controller until the queue runs out.
        std::uint64_t LastItem = 0;
        bool bStarted = false;
        while (true) {
            const PlaybackSnapshot S = Controller.GetSnapshot();
            if (S.Current) {
                bStarted = true;
                if (S.Current->ItemId != LastItem) {
                    LastItem = S.Current->ItemId;
                    std::printf("\n[%zu/%zu] %s\n", Queue.GetCurrentIndex() + 1, Tracks.size(), S.Current->Song.VideoId.c_str());
                }
            } else if (bStarted || !S.LastError.empty()) {
                if (!S.LastError.empty()) {
                    std::printf("\n  last error: %s\n", S.LastError.c_str());
                }
                break;
            }
            while (KeyWaiting()) {
                const int Key = ReadKey();
                if (Key == 0 || Key == 224) {
                    const int Arrow = ReadKey();
                    if (Arrow == 75) {
                        Controller.Seek(std::max(S.Position - std::chrono::milliseconds{10'000}, std::chrono::milliseconds{0}));
                    } else if (Arrow == 77) {
                        Controller.Seek(S.Position + std::chrono::milliseconds{10'000});
                    }
                } else if (Key == ' ') {
                    Controller.TogglePause();
                } else if (Key == 'n') {
                    Controller.Next();
                } else if (Key == 'p') {
                    Controller.Previous();
                } else if (Key == 'q') {
                    Controller.Stop();
                    Controller.WaitIdle();
                    Reporter.Flush();
                    std::printf("\n");
                    return 0;
                }
            }
            const long long Pos = S.Position.count() / 1000;
            const long long Dur = S.Duration.count() / 1000;
            std::printf("\r  %02lld:%02lld / %02lld:%02lld  %-9s %-8s %s%s", Pos / 60, Pos % 60, Dur / 60, Dur % 60, PlayerStateName(S.State),
                        S.Source.c_str(), S.bAd ? "[ad] " : "", S.bOnline ? "" : "[offline]");
            if (bSpectrum) {
                const AudioSpectrum& Levels = Analyzer.Update(Native.GetPlayer().GetAudioTap(), 0.15f);
                std::printf(" %s rms %.2f%s", SpectrumBars(Levels).c_str(), Levels.Rms, Levels.Beat > 0.5f ? " BEAT" : "     ");
            }
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds{150});
        }
        Controller.WaitIdle();
        Reporter.Flush();
        return 0;
    }
    if (Command == "lyrics" && Argv.size() >= 3) {
        bool bLrclib = true;
        bool bRefresh = false;
        std::string VideoId;
        for (std::size_t I = 2; I < Argv.size(); ++I) {
            if (Argv[I] == "--no-lrclib") {
                bLrclib = false;
            } else if (Argv[I] == "--refresh") {
                bRefresh = true;
            } else {
                VideoId = std::string(Argv[I]);
            }
        }
        // Wired like the engine (Engine::GetSyncedLyrics), with the same cache and offsets files.
        MusicApi Api(Session.InnerTube);
        Lyrics::LyricsCache Cache(Paths::GetCacheDir() / "lyrics");
        Lyrics::LyricsOffsetStore Offsets(Paths::GetDataDir() / "lyrics_offsets.json");
        Lyrics::YtmTimedProvider Timed([&Api](const std::string& Id, std::int64_t Ms, const std::stop_token& T) { return Api.GetTimedLyrics(Id, Ms, T); });
        Lyrics::LrclibProvider Lrclib([&Session](const HttpRequest& R, const std::stop_token& T) { return Session.Http.Send(R, T); }, bLrclib);
        Lyrics::YtmPlainProvider Plain([&Api](const std::string& Id, const std::stop_token& T) { return Api.GetLyrics(Id, T); });
        Lyrics::LyricsService Service(Cache, Offsets, {&Timed, &Lrclib, &Plain});
        if (bRefresh) {
            (void)Cache.Remove(VideoId);
        }
        bool bDescribed = false;
        const auto Describe = [&](const std::stop_token& T) -> Result<Lyrics::TrackQuery> {
            bDescribed = true;
            Result<Pages::WatchNext> Next = Api.GetWatchNext(VideoId, {}, T);
            if (!Next) {
                return std::unexpected(Next.error());
            }
            Lyrics::TrackQuery Query{.VideoId = VideoId, .LyricsBrowseId = Next->LyricsBrowseId};
            for (const Track& Song : Next->Queue) {
                if (Song.VideoId == VideoId) {
                    Query.Title = Song.Title;
                    Query.Artist = Song.Artists.empty() ? std::string() : Song.Artists.front().Name;
                    Query.Album = Song.Album.Name;
                    Query.DurationMs = static_cast<std::int64_t>(Song.DurationSeconds) * 1000;
                    break;
                }
            }
            std::printf("track:    %s / %s / %s (%lld s)\n", Query.Title.c_str(), Query.Artist.c_str(), Query.Album.c_str(),
                        static_cast<long long>(Query.DurationMs / 1000));
            return Query;
        };
        const Result<std::optional<Lyrics::Document>> Doc = Service.Get(VideoId, Describe, {});
        if (!Doc) {
            return Fail(Doc.error());
        }
        if (!*Doc) {
            std::printf("no lyrics (%s)\n", bDescribed ? "no provider had any" : "remembered from an earlier lookup");
            return 0;
        }
        const Lyrics::Document& D = **Doc;
        const char* Origin = D.Origin == Lyrics::Source::YtmTimed ? "YouTube Music (timed)" : D.Origin == Lyrics::Source::Lrclib ? "LRCLIB" : "YouTube Music (plain)";
        std::printf("source:   %s, \"%s\"%s\nsynced:   %s%s\noffset:   %lld ms\nlines:    %zu\n\n", Origin, D.Attribution.c_str(), bDescribed ? "" : " (cache)",
                    D.bSynced ? "yes" : "no", D.bWordTimed ? " (word timing)" : "", static_cast<long long>(D.OffsetMs), D.Lines.size());
        int Verse = 0;
        for (const Lyrics::Line& L : D.Lines) {
            if (L.Verse != Verse) {
                std::printf("\n");
                Verse = L.Verse;
            }
            if (D.bSynced) {
                std::printf("[%02lld:%05.2f -> %02lld:%05.2f] %s\n", static_cast<long long>(L.StartMs / 60000), static_cast<double>(L.StartMs % 60000) / 1000.0,
                            static_cast<long long>(L.EndMs / 60000), static_cast<double>(L.EndMs % 60000) / 1000.0, L.Text.c_str());
            } else {
                std::printf("%s\n", L.Text.c_str());
            }
        }
        return 0;
    }
    if (Command == "record-as" && Argv.size() == 6) {
        // One request as another InnerTube client (spikes such as 8.1.1). The answer goes to
        // the gitignored local/ folder only; scrub it before it becomes a fixture.
        if (Argv[2] != "android_music") {
            PrintUsage();
            return 1;
        }
        Result<nlohmann::json> Body = ParseJson(Argv[4]);
        if (!Body) {
            return Fail(Body.error());
        }
        Result<nlohmann::json> Response = Session.InnerTube.PostAs(ClientProfiles::AndroidMusic(), Argv[3], std::move(*Body));
        if (!Response) {
            return Fail(Response.error());
        }
        const std::filesystem::path Dir = std::filesystem::current_path() / "local" / "fixtures";
        std::filesystem::create_directories(Dir);
        const std::filesystem::path Out = Dir / (std::string(Argv[5]) + ".json");
        std::ofstream(Out, std::ios::binary) << Response->dump(2);
        std::printf("recorded -> %s (top-level keys:", FsNoThrow::ToUtf8(Out).c_str());
        for (const auto& [Key, Value] : Response->items()) {
            std::printf(" %s", Key.c_str());
        }
        std::printf(")\n");
        return 0;
    }
    if ((Command == "raw" && Argv.size() == 4) || (Command == "record" && Argv.size() == 5)) {
        Result<nlohmann::json> Body = ParseJson(Argv[3]);
        if (!Body) {
            return Fail(Body.error());
        }
        Result<nlohmann::json> Response = Session.InnerTube.Post(Argv[2], std::move(*Body));
        if (!Response) {
            return Fail(Response.error());
        }
        if (Command == "raw") {
            std::printf("%s\n", Response->dump(2).c_str());
            return 0;
        }
        // Raw captures hold personal data: they only ever go to the gitignored local/ folder.
        const std::filesystem::path Dir = std::filesystem::current_path() / "local" / "fixtures";
        std::filesystem::create_directories(Dir);
        const std::filesystem::path Out = Dir / (std::string(Argv[4]) + ".json");
        std::ofstream(Out, std::ios::binary) << Response->dump(2);
        std::printf("recorded -> %s\nnext: ytm-cli scrub %s tests/fixtures/<name>.json\n", FsNoThrow::ToUtf8(Out).c_str(), FsNoThrow::ToUtf8(Out).c_str());
        return 0;
    }

    PrintUsage();
    return 1;
}
