#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <vector>

#include "engine/Public/Core/TaskPool.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

TEST(TaskPool, RunsTasksAndReturnsValues) {
    TaskPool Pool(4);
    std::vector<std::future<int>> Futures;
    for (int Index = 0; Index < 100; ++Index) {
        Futures.push_back(Pool.Submit([Index](std::stop_token) { return Index * 2; }));
    }
    int Sum = 0;
    for (auto& Future : Futures) {
        Sum += Future.get();
    }
    EXPECT_EQ(Sum, 2 * (99 * 100 / 2));
}

TEST(TaskPool, PropagatesExceptionsThroughFuture) {
    TaskPool Pool(1);
    auto Future = Pool.Submit([](std::stop_token) -> int { throw std::runtime_error("boom"); });
    EXPECT_THROW(Future.get(), std::runtime_error);
}

TEST(TaskPool, ShutdownStopsLongRunningTasksCooperatively) {
    std::atomic<bool> bSawStop{false};
    std::future<void> Future;
    const auto Start = std::chrono::steady_clock::now();
    {
        TaskPool Pool(1);
        Future = Pool.Submit([&](std::stop_token Token) {
            while (!Token.stop_requested()) {
                std::this_thread::sleep_for(1ms);
            }
            bSawStop = true;
        });
        std::this_thread::sleep_for(20ms);
    } // destructor requests stop and joins
    EXPECT_TRUE(bSawStop.load());
    EXPECT_LT(std::chrono::steady_clock::now() - Start, 2s);
}

TEST(TaskPool, DefaultWorkerCountIsAtLeastTwo) {
    TaskPool Pool;
    EXPECT_GE(Pool.GetWorkerCount(), 2u);
}
