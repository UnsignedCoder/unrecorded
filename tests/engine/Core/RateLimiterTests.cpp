#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include "engine/Public/Core/RateLimiter.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    /** Manually advanced clock so the bucket maths is tested without sleeping. */
    struct FakeClock {
        RateLimiter::Clock::time_point Now = RateLimiter::Clock::time_point{} + 1h;
        RateLimiter::NowFunction Fn() { return [this] { return Now; }; }
    };
} // namespace

TEST(RateLimiter, BurstThenRefill) {
    FakeClock Clock;
    RateLimiter Limiter(3, 1.0, 0ms, Clock.Fn()); // burst 3, 1 token/s

    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_FALSE(Limiter.TryAcquire()) << "burst exhausted";
    EXPECT_GE(Limiter.GetWaitTime().count(), 999);

    Clock.Now += 500ms;
    EXPECT_FALSE(Limiter.TryAcquire());
    Clock.Now += 500ms;
    EXPECT_TRUE(Limiter.TryAcquire()) << "one token after one second";
}

TEST(RateLimiter, NeverExceedsCapacity) {
    FakeClock Clock;
    RateLimiter Limiter(2, 10.0, 0ms, Clock.Fn());
    Clock.Now += 1h;
    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_FALSE(Limiter.TryAcquire());
}

TEST(RateLimiter, MatchesJamDocReactionBucket) {
    // The Jam TDD section 13: 10 reactions burst, refilling at 3/s.
    FakeClock Clock;
    RateLimiter Limiter(10, 3.0, 0ms, Clock.Fn());
    int Allowed = 0;
    for (int Tap = 0; Tap < 20; ++Tap) {
        Allowed += Limiter.TryAcquire() ? 1 : 0;
    }
    EXPECT_EQ(Allowed, 10);
    Clock.Now += 1s;
    Allowed = 0;
    for (int Tap = 0; Tap < 20; ++Tap) {
        Allowed += Limiter.TryAcquire() ? 1 : 0;
    }
    EXPECT_EQ(Allowed, 3);
}

TEST(RateLimiter, AcquireBlocksThenSucceedsAndIsCancellable) {
    RateLimiter Limiter(1, 50.0); // real clock: one token every 20ms
    std::stop_source Stop;
    EXPECT_TRUE(Limiter.Acquire(Stop.get_token()));
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_TRUE(Limiter.Acquire(Stop.get_token()));
    EXPECT_GE(std::chrono::steady_clock::now() - Start, 10ms);

    RateLimiter Slow(1, 0.01); // effectively never refills
    EXPECT_TRUE(Slow.TryAcquire());
    std::jthread Canceller([&Stop] { std::this_thread::sleep_for(30ms); Stop.request_stop(); });
    EXPECT_FALSE(Slow.Acquire(Stop.get_token())) << "returns false once cancelled";
}
