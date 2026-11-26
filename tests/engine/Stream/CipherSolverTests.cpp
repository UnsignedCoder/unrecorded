#include <gtest/gtest.h>

#include <fstream>
#include <regex>
#include <sstream>

#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path JsboxDir() {
        return JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    }
} // namespace

TEST(CipherSolver, RefusesTamperedSolverFiles) {
    const auto Dir = std::filesystem::temp_directory_path() / "ytm-ejs-tampered";
    std::filesystem::create_directories(Dir);
    std::filesystem::copy_file(JsboxDir() / "ejs" / "lib.min.js", Dir / "lib.min.js", std::filesystem::copy_options::overwrite_existing);
    { std::ofstream(Dir / "core.min.js") << "var jsc = function(){ /* evil */ };"; }
    JsSandbox Box(JsboxDir() / "ytm-jsbox.exe");
    CipherSolver Solver(Box, Dir);
    auto R = Solver.PreparePlayer("b485e332", "var x = 1;");
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::CryptoError);
    EXPECT_FALSE(Solver.IsPrepared("b485e332"));
}

TEST(CipherSolver, RejectsBadPlayerIdsAndUnpreparedSolve) {
    JsSandbox Box(JsboxDir() / "ytm-jsbox.exe");
    CipherSolver Solver(Box, JsboxDir() / "ejs");
    EXPECT_EQ(Solver.PreparePlayer("../../evil", "x").error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Solver.Solve({"abc"}, {}).error().Code, ErrorCode::InvalidState);
}

// Real base.js from YouTube: proves sig + n are solved, and that the result is
// deterministic and different from the input (i.e. a transform actually ran).
TEST(CipherSolver, LIVE_SolvesCurrentPlayer) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, std::filesystem::temp_directory_path() / "ytm-solver-context.json", std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    auto Config = Client.GetConfig(true);
    ASSERT_TRUE(Config) << Config.error().ToString();
    auto Js = Http.Send(HttpRequest{.Url = "https://music.youtube.com" + Config->PlayerJsUrl, .MaxResponseBytes = 16 * 1024 * 1024});
    ASSERT_TRUE(Js) << Js.error().ToString();

    const auto Cache = std::filesystem::temp_directory_path() / "ytm-solver-cache";
    std::filesystem::remove_all(Cache);
    JsSandbox Box(JsboxDir() / "ytm-jsbox.exe");
    {
        CipherSolver Solver(Box, JsboxDir() / "ejs", Cache);
        auto Prepared = Solver.PreparePlayer(Config->PlayerId, Js->Body);
        ASSERT_TRUE(Prepared) << Prepared.error().ToString();
    }
    // Second solver: must come up from the disk cache without base.js.
    CipherSolver Solver(Box, JsboxDir() / "ejs", Cache);
    const auto Start = std::chrono::steady_clock::now();
    ASSERT_TRUE(Solver.PreparePlayer(Config->PlayerId, ""));
    const std::string Sig = "AOq0QJ8wRAIgTlFQhZJ8jCFfYrr0yKl9b3XMxJ9u-7JqzkQ5xJ7xYz4CIHo6Uq3ZxbXDOmN3LhT8bQZOqzP0EyYsX0tB2Xqv1aQd";
    const std::string N = "Xm9aQx2pLk7Rt4YvBn";
    auto R = Solver.Solve({Sig}, {N});
    ASSERT_TRUE(R) << R.error().ToString();
    std::printf("warm prepare+solve %lld ms\nsig -> %s\nn   %s -> %s\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count()),
                R->Sig.at(Sig).c_str(), N.c_str(), R->N.at(N).c_str());
    EXPECT_NE(R->Sig.at(Sig), Sig);
    EXPECT_NE(R->N.at(N), N);
    auto Again = Solver.Solve({Sig}, {N});
    ASSERT_TRUE(Again);
    EXPECT_EQ(Again->Sig.at(Sig), R->Sig.at(Sig));
    EXPECT_EQ(Again->N.at(N), R->N.at(N));
}
