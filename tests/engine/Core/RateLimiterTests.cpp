#include <gtest/gtest.h>

#include <chrono>
#include <limits>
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

// ADR-0236: asking for more than the bucket ever holds used to wait forever (with no stop token).
TEST(RateLimiter, ARequestOverCapacityIsRefusedAtOnce) {
    FakeClock Clock;
    RateLimiter Limiter(3, 1.0, 0ms, Clock.Fn());
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_FALSE(Limiter.Acquire(std::stop_token{}, 4.0)) << "never satisfiable: refused, not waited on";
    EXPECT_LT(std::chrono::steady_clock::now() - Start, 1s);
    EXPECT_FALSE(Limiter.TryAcquire(4.0));
    EXPECT_EQ(Limiter.GetWaitTime(4.0), std::chrono::milliseconds::max());
    EXPECT_FALSE(Limiter.Acquire(std::stop_token{}, -1.0)) << "a negative count would add tokens";
    EXPECT_FALSE(Limiter.TryAcquire(std::numeric_limits<double>::quiet_NaN()));
    EXPECT_TRUE(Limiter.Acquire(std::stop_token{}, 3.0)) << "exactly the capacity is fine";
    EXPECT_FALSE(Limiter.TryAcquire()) << "and it was taken";
}

// Review batch 4: TryAcquire forgave 1e-9 of refill rounding but GetWaitTime didn't, so a bucket
// a hair under one token said "wait 1 ms" for a request TryAcquire would grant at once.
TEST(RateLimiter, WaitTimeAndTryAcquireAgreeOnRoundingDust) {
    FakeClock Clock;
    RateLimiter Limiter(1, 0.5, 0ms, Clock.Fn());
    ASSERT_TRUE(Limiter.TryAcquire());
    Clock.Now += 2s - 1ns; // refills to 1 - 5e-10 tokens
    EXPECT_EQ(Limiter.GetWaitTime().count(), 0) << "TryAcquire grants this, so there is nothing to wait for";
    EXPECT_TRUE(Limiter.TryAcquire());
    EXPECT_GT(Limiter.GetWaitTime().count(), 0);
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
