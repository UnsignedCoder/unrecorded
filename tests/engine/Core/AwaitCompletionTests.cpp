#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <stop_token>
#include <string>
#include <thread>

#include "engine/Public/Core/AwaitCompletion.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

TEST(AwaitCompletion, ReturnsTheOutcomeDeliveredOnAnotherThread) {
    std::jthread Worker;
    const Result<int> R = AwaitCompletion::Wait<int>([&](std::function<void(Result<int>)> Done) {
        Worker = std::jthread([Done = std::move(Done)] {
            std::this_thread::sleep_for(20ms);
            Done(42);
        });
    });
    ASSERT_TRUE(R);
    EXPECT_EQ(*R, 42);
}

TEST(AwaitCompletion, ReturnsAnOutcomeDeliveredSynchronously) {
    const Result<std::string> R =
        AwaitCompletion::Wait<std::string>([](std::function<void(Result<std::string>)> Done) { Done(MakeError(ErrorCode::NotSignedIn, "x")); });
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::NotSignedIn);
}

TEST(AwaitCompletion, AStopEndsTheWaitWithCancelledAndALateCompletionIsHarmless) {
    std::function<void(Result<int>)> Held;
    std::stop_source Stop;
    std::jthread Stopper([&Stop] {
        std::this_thread::sleep_for(30ms);
        Stop.request_stop();
    });
    const auto Started = std::chrono::steady_clock::now();
    const Result<int> R = AwaitCompletion::WaitUnlessStopped<int>(Stop.get_token(), [&](std::function<void(Result<int>)> Done) { Held = std::move(Done); });
    ASSERT_FALSE(R);
    EXPECT_EQ(R.error().Code, ErrorCode::Cancelled);
    EXPECT_LT(std::chrono::steady_clock::now() - Started, 5s);
    Held(7); // the command finishing after the waiter left must not touch freed state
}

TEST(AwaitCompletion, AnAlreadyStoppedTokenStillTakesAnOutcomeThatIsAlreadyThere) {
    std::stop_source Stop;
    Stop.request_stop();
    const Result<int> R = AwaitCompletion::WaitUnlessStopped<int>(Stop.get_token(), [](std::function<void(Result<int>)> Done) { Done(5); });
    ASSERT_TRUE(R);
    EXPECT_EQ(*R, 5);
}

TEST(AwaitCompletion, WaitIgnoresNoStopBecauseMutationsMustFinish) {
    // Wait has no token at all: the only way out is the outcome.
    std::jthread Worker;
    const Result<void> R = AwaitCompletion::Wait<void>([&](std::function<void(Result<void>)> Done) {
        Worker = std::jthread([Done = std::move(Done)] {
            std::this_thread::sleep_for(10ms);
            Done({});
        });
    });
    EXPECT_TRUE(R);
}
