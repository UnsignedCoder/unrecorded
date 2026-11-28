#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>
#include <thread>

#include "engine/Public/Core/IdentityBoundFile.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::string ReadAll(const std::filesystem::path& File) {
        std::ifstream In(File, std::ios::binary);
        std::stringstream S;
        S << In.rdbuf();
        return S.str();
    }
} // namespace

TEST(IdentityBoundFile, WritesNothingUntilBound) {
    IdentityBoundFile File;
    bool bProduced = false;
    EXPECT_TRUE(File.Write([&] { bProduced = true; return std::string("x"); }));
    EXPECT_FALSE(bProduced);
    EXPECT_TRUE(File.GetPath().empty());
}

// Own-code review 2026-11-28 (ADR-0225): the throttled resume save ran on the pool beside an
// account switch. A save that read account A's queue, then the path after the switch, wrote A's
// queue into B's queue.json, where the switch loaded it. A rebind now waits for a write that is
// producing its content, and the write goes to the path that content was made for.
TEST(IdentityBoundFile, ARebindWaitsForAWriteInProgressAndTheWriteKeepsItsPath) {
    const std::filesystem::path Dir = Testing::TestTempDir("identity-bound-file");
    std::error_code Ec;
    std::filesystem::remove_all(Dir, Ec);
    std::filesystem::create_directories(Dir);
    const std::filesystem::path A = Dir / "queue-aaaaaaaaaaaaaaaa.json";
    const std::filesystem::path B = Dir / "queue-bbbbbbbbbbbbbbbb.json";
    std::ofstream(B, std::ios::binary) << "B's queue";

    IdentityBoundFile File;
    File.Rebind(A);
    std::string State = "A's queue"; // what the switch replaces (the engine's queue)

    std::promise<void> Producing;
    std::promise<void> Release;
    std::shared_future<void> Released = Release.get_future().share();
    std::thread Saver([&] {
        (void)File.Write([&] {
            const std::string Text = State; // the content is taken first...
            Producing.set_value();
            Released.wait(); // ...then the switch tries to run
            return Text;
        });
    });
    Producing.get_future().wait();

    std::atomic<bool> bSwitched{false};
    std::string LoadedByTheSwitch;
    std::thread Switcher([&] {
        File.Rebind(B, [&](const std::filesystem::path& Bound) {
            bSwitched = true;
            State.clear();
            LoadedByTheSwitch = ReadAll(Bound);
        });
    });
    std::this_thread::sleep_for(100ms);
    EXPECT_FALSE(bSwitched.load()) << "the switch must wait for the save in progress";
    Release.set_value();
    Saver.join();
    Switcher.join();

    EXPECT_TRUE(bSwitched.load());
    EXPECT_EQ(ReadAll(A), "A's queue") << "the save went to the file its content belongs to";
    EXPECT_EQ(ReadAll(B), "B's queue") << "B's file never got A's queue";
    EXPECT_EQ(LoadedByTheSwitch, "B's queue");
    EXPECT_EQ(File.GetPath(), B);
}
