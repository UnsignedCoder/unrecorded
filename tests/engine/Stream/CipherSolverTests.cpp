#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>
#include <regex>
#include <sstream>

#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    std::filesystem::path JsboxDir() {
        return JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    }
} // namespace

TEST(CipherSolver, RefusesTamperedSolverFiles) {
    const auto Dir = Testing::TestTempDir("ytm-ejs-tampered");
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
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-solver-context.json"), std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    auto Config = Client.GetConfig(true);
    ASSERT_TRUE(Config) << Config.error().ToString();
    auto Js = Http.Send(HttpRequest{.Url = "https://music.youtube.com" + Config->PlayerJsUrl, .MaxResponseBytes = 16 * 1024 * 1024});
    ASSERT_TRUE(Js) << Js.error().ToString();

    const auto Cache = Testing::TestTempDir("ytm-solver-cache");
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

// 3.2.5: every player recorded with `ytm-cli record-player` (local/fixtures/base_<id>.js plus
// base_<id>.pairs.json) must still solve to the recorded outputs. Run this after re-vendoring
// the solver: it catches regressions offline, against players YouTube no longer serves.
TEST(CipherSolver, FIXTURE_RecordedPlayersSolveToRecordedOutputs) {
    const std::filesystem::path Dir = YTM_LOCAL_FIXTURES_DIR;
    std::vector<std::filesystem::path> Players;
    std::error_code Ec;
    for (const auto& Entry : std::filesystem::directory_iterator(Dir, Ec)) {
        const std::string Name = Entry.path().filename().string();
        if (Name.starts_with("base_") && Name.ends_with(".js") && std::filesystem::exists(Dir / (Name.substr(0, Name.size() - 3) + ".pairs.json"))) {
            Players.push_back(Entry.path());
        }
    }
    if (Players.empty()) {
        GTEST_SKIP() << "no recorded players in " << Dir.string() << " (run: ytm-cli record-player)";
    }
    const auto BoxDir = JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    JsSandbox Box(BoxDir / "ytm-jsbox.exe");
    CipherSolver Solver(Box, BoxDir / "ejs"); // no disk cache: exercise preprocessing every time
    for (const auto& JsPath : Players) {
        const std::string Name = JsPath.filename().string();
        const std::string PlayerId = Name.substr(5, Name.size() - 8);
        std::ifstream JsFile(JsPath, std::ios::binary);
        const std::string Js{std::istreambuf_iterator<char>(JsFile), std::istreambuf_iterator<char>()};
        std::ifstream PairsFile(Dir / ("base_" + PlayerId + ".pairs.json"), std::ios::binary);
        const auto Pairs = nlohmann::json::parse(PairsFile);
        ASSERT_TRUE(Solver.PreparePlayer(PlayerId, Js)) << PlayerId;
        std::vector<std::string> Sig, N;
        for (const auto& [In, Out] : Pairs.at("sig").items()) { Sig.push_back(In); }
        for (const auto& [In, Out] : Pairs.at("n").items()) { N.push_back(In); }
        auto Solved = Solver.Solve(Sig, N);
        ASSERT_TRUE(Solved) << PlayerId << ": " << Solved.error().ToString();
        for (const auto& [In, Out] : Pairs.at("sig").items()) { EXPECT_EQ(Solved->Sig.at(In), Out.get<std::string>()) << PlayerId << " sig"; }
        for (const auto& [In, Out] : Pairs.at("n").items()) { EXPECT_EQ(Solved->N.at(In), Out.get<std::string>()) << PlayerId << " n"; }
        std::printf("player %s: %zu sig + %zu n pairs match\n", PlayerId.c_str(), Sig.size(), N.size());
    }
}

// 14.1.6: code loaded into a box dies with it. After the box is replaced (here a host timeout; on
// Android also the 60 s idle unbind) Solve puts the solver and the cached player back by itself;
// without a disk cache it says so and the next PreparePlayer starts over.
TEST(CipherSolver, FIXTURE_SolveSurvivesAReplacedBox) {
#ifdef NDEBUG
    GTEST_SKIP() << "release boxes have no stall op";
#endif
    const std::filesystem::path Dir = YTM_LOCAL_FIXTURES_DIR;
    std::filesystem::path JsPath;
    std::error_code Ec;
    for (const auto& Entry : std::filesystem::directory_iterator(Dir, Ec)) {
        const std::string Name = Entry.path().filename().string();
        if (Name.starts_with("base_") && Name.ends_with(".js") && std::filesystem::exists(Dir / (Name.substr(0, Name.size() - 3) + ".pairs.json"))) {
            JsPath = Entry.path();
            break;
        }
    }
    if (JsPath.empty()) {
        GTEST_SKIP() << "no recorded player (run: ytm-cli record-player)";
    }
    const std::string Name = JsPath.filename().string();
    const std::string PlayerId = Name.substr(5, Name.size() - 8);
    std::ifstream JsFile(JsPath, std::ios::binary);
    const std::string Js{std::istreambuf_iterator<char>(JsFile), std::istreambuf_iterator<char>()};
    std::ifstream PairsFile(Dir / ("base_" + PlayerId + ".pairs.json"), std::ios::binary);
    const auto Pairs = nlohmann::json::parse(PairsFile);
    std::vector<std::string> N;
    for (const auto& [In, Out] : Pairs.at("n").items()) { N.push_back(In); }

    const auto Cache = Testing::TestTempDir("ytm-replaced-box-cache");
    std::filesystem::remove_all(Cache, Ec);
    JsSandbox Box(JsboxDir() / "ytm-jsbox.exe");
    CipherSolver Solver(Box, JsboxDir() / "ejs", Cache);
    ASSERT_TRUE(Solver.PreparePlayer(PlayerId, Js));
    const std::uint64_t First = Box.CurrentBox();
    ASSERT_FALSE(Box.StallForTest(std::chrono::seconds(30), std::chrono::milliseconds(200))) << "the host gives up on the wedged box";
    EXPECT_EQ(Box.CurrentBox(), 0u);
    auto Solved = Solver.Solve({}, N);
    ASSERT_TRUE(Solved) << Solved.error().ToString();
    EXPECT_NE(Box.CurrentBox(), First);
    for (const auto& [In, Out] : Pairs.at("n").items()) { EXPECT_EQ(Solved->N.at(In), Out.get<std::string>()); }

    CipherSolver Uncached(Box, JsboxDir() / "ejs");
    ASSERT_TRUE(Uncached.PreparePlayer(PlayerId, Js));
    ASSERT_FALSE(Box.StallForTest(std::chrono::seconds(30), std::chrono::milliseconds(200)));
    const auto Lost = Uncached.Solve({}, N);
    ASSERT_FALSE(Lost);
    EXPECT_EQ(Lost.error().Code, ErrorCode::InvalidState);
    EXPECT_FALSE(Uncached.IsPrepared(PlayerId));
    ASSERT_TRUE(Uncached.PreparePlayer(PlayerId, Js));
    EXPECT_TRUE(Uncached.Solve({}, N));
}

// M6 security pass: player code runs in the same JS context as our glue and can redefine
// ytmSolve/JSON. Hostile reply shapes must be errors, never a crash (nlohmann value()/at()
// throw), and a poisoned prepared player (and its disk cache) must be dropped so a restart
// doesn't crash-loop on it. Uses a recorded player (skips without one).
TEST(CipherSolver, FIXTURE_HostileSolverRepliesAreErrorsNotCrashes) {
    const std::filesystem::path Dir = YTM_LOCAL_FIXTURES_DIR;
    std::filesystem::path JsPath;
    std::error_code Ec;
    for (const auto& Entry : std::filesystem::directory_iterator(Dir, Ec)) {
        const std::string Name = Entry.path().filename().string();
        if (Name.starts_with("base_") && Name.ends_with(".js")) {
            JsPath = Entry.path();
            break;
        }
    }
    if (JsPath.empty()) {
        GTEST_SKIP() << "no recorded player (run: ytm-cli record-player)";
    }
    const std::string Name = JsPath.filename().string();
    const std::string PlayerId = Name.substr(5, Name.size() - 8);
    std::ifstream JsFile(JsPath, std::ios::binary);
    const std::string Js{std::istreambuf_iterator<char>(JsFile), std::istreambuf_iterator<char>()};
    const auto BoxDir = JsSandbox::DefaultExePath().parent_path().parent_path() / "jsbox";
    const auto Cache = Testing::TestTempDir("ytm-hostile-solver-cache");
    std::filesystem::remove_all(Cache, Ec);
    JsSandbox Box(BoxDir / "ytm-jsbox.exe");
    CipherSolver Solver(Box, BoxDir / "ejs", Cache);
    ASSERT_TRUE(Solver.PreparePlayer(PlayerId, Js));
    ASSERT_TRUE(std::filesystem::exists(Cache / (PlayerId + ".pp.js")));

    for (const char* Hostile : {
             "ytmSolve = function(){ return '[1,2,3]' }",                                          // not an object
             "ytmSolve = function(){ return JSON.stringify({responses: [1]}) }",                   // element not an object
             "ytmSolve = function(){ return JSON.stringify({responses: [{type: 5, data: {}}]}) }", // type not a string
             "ytmSolve = function(){ return JSON.stringify({responses: [{type: 'result', data: {other: 'x'}}]}) }", // wrong key
             "ytmSolve = function(){ return JSON.stringify({responses: [{type: 'result', data: {abc: 7}}]}) }",    // non-string answer
         }) {
        ASSERT_TRUE(Solver.PreparePlayer(PlayerId, Js)); // re-prepare (each hostile reply drops it)
        ASSERT_TRUE(Box.Load(Hostile));
        auto Solved = Solver.Solve({}, {"abc"});
        ASSERT_FALSE(Solved) << Hostile;
        EXPECT_EQ(Solved.error().Code, ErrorCode::ParseError) << Hostile;
    }
    EXPECT_FALSE(Solver.IsPrepared(PlayerId));                              // dropped in memory...
    EXPECT_FALSE(std::filesystem::exists(Cache / (PlayerId + ".pp.js")));    // ...and on disk
}
