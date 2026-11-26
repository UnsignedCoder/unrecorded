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
                    "  play-file <file.m4a> [volume]   play a local MP4/AAC file through the engine\n");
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
