#include <chrono>
#include <cstdio>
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
#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/DevTools/FixtureScrubber.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/InnerTube/Parsers/Pages.h"

using nlohmann::json;
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "engine/Public/Stream/StreamResolver.h"
#include "engine/Public/Stream/StreamSource.h"

#include <conio.h>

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
        CredentialStore Credentials{Paths::GetDataDir() / "cookies.bin"};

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

    /** @brief Parses "normal" / "low"; anything else is Auto. */
    AudioQuality ParseQuality(std::string_view Text) {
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
                    "  login                           sign in with Google in a secure window\n"
                    "  login-import <cookies.txt>      import a Netscape cookies.txt export instead\n"
                    "  logout                          delete the stored session and login profile\n"
                    "  whoami                          show the signed-in account and Premium status\n"
                    "  browse home|explore|charts|moods|library|history|liked\n"
                    "  browse playlist|album|artist|search|next <id-or-query>\n"
                    "                                  fetch + parse a page, print canonical JSON\n"
                    "  raw <endpoint> <json-body>    POST to an InnerTube endpoint, print the JSON\n"
                    "  record <endpoint> <json> <name> save a raw response to local/fixtures/<name>.json\n"
                    "  scrub <in.json> <out.json>      scrub personal data from a recorded fixture\n"
                    "  devices                         list audio output devices (* = default)\n"
                    "  play-file <file.m4a> [volume]   play a local MP4/AAC file through the engine\n"
                    "  resolve <videoId> [auto|normal|low]  resolve a playable stream (no audio)\n"
                    "  canary [videoId]                stream health check: resolve + fetch the first 64 KB\n"
                    "  play <videoId...>               stream tracks natively; keys: space pause,\n"
                    "                                  left/right seek 10 s, n next, q quit\n");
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
        std::printf("ytm-cli %s\n", EngineVersion);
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

    if (Command == "paths") {
        std::printf("data:     %s\nlocal:    %s\nlogs:     %s\ncache:    %s\nsettings: %s\n", Paths::GetDataDir().string().c_str(),
                    Paths::GetLocalDir().string().c_str(), Paths::GetLogsDir().string().c_str(), Paths::GetCacheDir().string().c_str(),
                    Paths::GetSettingsFile().string().c_str());
        return 0;
    }

    if (Command == "devices") {
        for (const OutputDevice& D : ListOutputDevices()) {
            std::printf("%s %s\n    id: %s\n", D.bIsDefault ? "*" : " ", D.Name.c_str(), D.Id.c_str());
        }
        return 0;
    }
    if (Command == "play-file" && Argv.size() >= 3) {
        auto Decoder = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(std::string(Argv[2])));
        if (!Decoder) {
            return Fail(Decoder.error());
        }
        Player P;
        if (Argv.size() >= 4) {
            P.SetVolume(std::stof(std::string(Argv[3])));
        }
        if (const Result<void> Loaded = P.Load(std::move(*Decoder)); !Loaded) {
            return Fail(Loaded.error());
        }
        P.Play();
        std::printf("Playing %s (%lld s). Ctrl+C to stop.\n", std::string(Argv[2]).c_str(), static_cast<long long>(P.GetDuration().count() / 1000));
        while (P.GetState() == PlayerState::Playing || P.GetState() == PlayerState::Buffering) {
            std::printf("\r  %5.1f s", static_cast<double>(P.GetPosition().count()) / 1000.0);
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds{250});
        }
        std::printf("\n%s (underruns: %llu)\n", PlayerStateName(P.GetState()), static_cast<unsigned long long>(P.GetUnderrunCount()));
        return P.GetState() == PlayerState::Ended ? 0 : 1;
    }
    if (Command == "scrub" && Argv.size() == 4) {
        Result<nlohmann::json> Doc = ParseJson(ReadFile(std::string(Argv[2])));
        if (!Doc) {
            return Fail(Doc.error());
        }
        FixtureScrubber Scrubber;
        Scrubber.Scrub(*Doc);
        std::ofstream(std::string(Argv[3]), std::ios::binary) << Doc->dump(2);
        std::printf("scrubbed -> %s (review the diff before committing)\n", std::string(Argv[3]).c_str());
        return 0;
    }

    CliSession Session;

    if (Command == "login") {
        Result<CookieJar> Jar = RunInteractiveLogin(LoginOptions{.ProfileDirectory = Paths::GetLocalDir() / "webview2-login"});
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
        DeleteLoginProfile(Paths::GetLocalDir() / "webview2-login");
        Session.Bootstrap.Invalidate();
        std::printf("Signed out: stored session and login profile deleted.\n");
        return 0;
    }
    if (Command == "whoami") {
        AccountManager Accounts(Session.InnerTube);
        const Result<AccountInfo> Info = Accounts.FetchAccount();
        if (!Info) {
            return Fail(Info.error());
        }
        std::printf("name:    %s\nhandle:  %s\npremium: %s\n", Info->Name.c_str(), Info->Handle.c_str(), Info->bIsPremium ? "true" : "false");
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
        if (What == "charts") { return Emit(Api.GetShelfPage(Pages::BrowseIds::Charts)); }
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
        StreamStack Stack(Session);
        if (!Session.InnerTube.HasSession()) {
            std::printf("note: signed out. YouTube serves only about the first minute of each track without a\n"
                        "      PoToken; sign in with Premium for full playback (ADR-0017).\n");
        }
        Player P;
        std::size_t FirstId = 2;
        if (Argv[2] == "--volume" && Argv.size() >= 5) {
            P.SetVolume(std::stof(std::string(Argv[3])));
            FirstId = 4;
        }
        for (std::size_t I = FirstId; I < Argv.size(); ++I) {
            const std::string VideoId(Argv[I]);
            std::printf("[%zu/%zu] %s: resolving...\n", I - FirstId + 1, Argv.size() - FirstId, VideoId.c_str());
            Result<OpenedStream> Opened = OpenStream(Stack.Resolver, Session.Http, VideoId);
            if (!Opened) {
                std::fprintf(stderr, "  skipped: %s\n", Opened.error().ToString().c_str());
                continue;
            }
            auto Decoder = CreateMediaFoundationDecoder(Opened->Source);
            if (!Decoder) {
                std::fprintf(stderr, "  skipped: %s\n", Decoder.error().ToString().c_str());
                continue;
            }
            P.SetTrackLoudnessDb(Opened->Stream.LoudnessDb ? static_cast<float>(*Opened->Stream.LoudnessDb) : 0.0f);
            if (const Result<void> Loaded = P.Load(std::move(*Decoder)); !Loaded) {
                std::fprintf(stderr, "  skipped: %s\n", Loaded.error().ToString().c_str());
                continue;
            }
            P.Play();
            const long long DurationS = P.GetDuration().count() / 1000;
            std::printf("  itag %d, %lld s\n", Opened->Stream.Itag, DurationS);
            bool bNext = false;
            while (!bNext) {
                const PlayerState S = P.GetState();
                if (S == PlayerState::Ended || S == PlayerState::Error) {
                    break;
                }
                while (_kbhit()) {
                    const int Key = _getch();
                    const auto Position = P.GetPosition();
                    if (Key == 0 || Key == 224) {
                        const int Arrow = _getch();
                        if (Arrow == 75) {
                            P.Seek(std::max(Position - std::chrono::milliseconds{10'000}, std::chrono::milliseconds{0}));
                        } else if (Arrow == 77) {
                            P.Seek(Position + std::chrono::milliseconds{10'000});
                        }
                    } else if (Key == ' ') {
                        if (P.GetState() == PlayerState::Paused) {
                            P.Play();
                        } else {
                            P.Pause();
                        }
                    } else if (Key == 'n') {
                        bNext = true;
                    } else if (Key == 'q') {
                        P.Stop();
                        std::printf("\n");
                        return 0;
                    }
                }
                const long long Pos = P.GetPosition().count() / 1000;
                std::printf("\r  %02lld:%02lld / %02lld:%02lld  %-9s", Pos / 60, Pos % 60, DurationS / 60, DurationS % 60, PlayerStateName(P.GetState()));
                std::fflush(stdout);
                std::this_thread::sleep_for(std::chrono::milliseconds{100});
            }
            std::printf("\n  %s (underruns: %llu, range requests: %llu)\n", PlayerStateName(P.GetState()),
                        static_cast<unsigned long long>(P.GetUnderrunCount()), static_cast<unsigned long long>(Opened->Source->GetRequestCount()));
            P.Stop();
        }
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
        std::printf("recorded -> %s\nnext: ytm-cli scrub %s tests/fixtures/<name>.json\n", Out.string().c_str(), Out.string().c_str());
        return 0;
    }

    PrintUsage();
    return 1;
}
