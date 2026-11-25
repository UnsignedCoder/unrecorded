#include <cstdio>
#include <string_view>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
#include "engine/Public/Core/Version.h"

using namespace unsignedhx;

/**
 * ytm-cli entry point.
 *
 * Each subcommand drives one engine subsystem with no UI. Subcommands are added as
 * their phase lands (whoami: P1, browse: P2, resolve: P3, play: P4, jam-client: P10).
 *
 * @see docs/TESTING.md
 */
int main(int ArgCount, char** Args) {
    HardenProcess();
    const std::string_view Command = ArgCount > 1 ? std::string_view(Args[1]) : std::string_view("help");

    if (Command == "version") {
        std::printf("ytm-cli %s\n", EngineVersion);
        return 0;
    }

    if (Command == "paths") {
        if (const Result<void> Init = Paths::Initialise(); !Init) {
            std::fprintf(stderr, "%s\n", Init.error().ToString().c_str());
            return 1;
        }
        Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());
        YTM_LOG(LogCore, Info, "ytm-cli {} paths resolved", EngineVersion);
        std::printf("data:     %s\nlocal:    %s\nlogs:     %s\ncache:    %s\nsettings: %s\n",
                    Paths::GetDataDir().string().c_str(), Paths::GetLocalDir().string().c_str(),
                    Paths::GetLogsDir().string().c_str(), Paths::GetCacheDir().string().c_str(),
                    Paths::GetSettingsFile().string().c_str());
        return 0;
    }

    std::printf("usage: ytm-cli <command>\n"
                "  version   print the engine version\n"
                "  paths     resolve and create the data/cache/log folders\n");
    return Command == "help" ? 0 : 1;
}
