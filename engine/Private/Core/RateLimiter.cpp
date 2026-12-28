#include "engine/Public/Core/RateLimiter.h"

#include <algorithm>
#include <condition_variable>
#include <thread>

namespace unsignedhx {

namespace {
    /** Refill arithmetic leaves sub-nanotoken dust; TryAcquire and GetWaitTime must agree on it. */
    constexpr double TokenTolerance = 1e-9;
} // namespace

RateLimiter::RateLimiter(const double InCapacity, const double InRefillPerSecond, const std::chrono::milliseconds InMaxJitter, NowFunction InNow)
    : Capacity(std::max(InCapacity, 1.0)),
      RefillPerSecond(std::max(InRefillPerSecond, 0.001)),
      Available(std::max(InCapacity, 1.0)),
      MaxJitter(InMaxJitter),
      Now(std::move(InNow)) {
    LastRefill = Now();
}

void RateLimiter::Refill() {
    const Clock::time_point Current = Now();
    const double Elapsed = std::chrono::duration<double>(Current - LastRefill).count();
    if (Elapsed > 0.0) {
        Available = std::min(Capacity, Available + Elapsed * RefillPerSecond);
        LastRefill = Current;
    }
}

bool RateLimiter::IsSatisfiable(const double Tokens) const {
    // NaN fails every comparison, so it lands here too; a negative count would add tokens.
    return Tokens >= 0.0 && Tokens <= Capacity + TokenTolerance;
}

bool RateLimiter::TryAcquire(const double Tokens) {
    if (!IsSatisfiable(Tokens)) {
        return false;
    }
    std::scoped_lock Lock(Mutex);
    Refill();
    if (Available + TokenTolerance < Tokens) {
        return false;
    }
    Available -= Tokens;
    return true;
}

std::chrono::milliseconds RateLimiter::GetWaitTime(const double Tokens) {
    if (!IsSatisfiable(Tokens)) {
        return std::chrono::milliseconds::max(); // never: the bucket can't hold that many
    }
    std::scoped_lock Lock(Mutex);
    Refill();
    // Same tolerance as TryAcquire: "wait 1 ms" for a request TryAcquire would grant now made
    // Acquire sleep for nothing.
    if (Available + TokenTolerance >= Tokens) {
        return std::chrono::milliseconds{0};
    }
    const double Seconds = (Tokens - Available) / RefillPerSecond;
    return std::chrono::milliseconds{static_cast<long long>(Seconds * 1000.0) + 1};
}

bool RateLimiter::Acquire(const std::stop_token& Token, const double Tokens) {
    if (!IsSatisfiable(Tokens)) {
        return false; // more than the bucket ever holds: waiting would never end (ADR-0236)
    }
    std::chrono::milliseconds Jitter{0};
    if (MaxJitter.count() > 0) {
        std::scoped_lock Lock(Mutex);
        Jitter = std::chrono::milliseconds{std::uniform_int_distribution<long long>(0, MaxJitter.count())(Random)};
    }

    // Interruptible sleep: wakes immediately when the stop token fires.
    std::mutex SleepMutex;
    std::condition_variable_any SleepCv;
    const auto InterruptibleSleep = [&](const std::chrono::milliseconds Duration) {
        std::unique_lock Lock(SleepMutex);
        SleepCv.wait_for(Lock, Token, Duration, [] { return false; });
        return !Token.stop_requested();
    };

    if (Jitter.count() > 0 && !InterruptibleSleep(Jitter)) {
        return false;
    }
    while (!Token.stop_requested()) {
        if (TryAcquire(Tokens)) {
            return true;
        }
        if (!InterruptibleSleep(std::max(GetWaitTime(Tokens), std::chrono::milliseconds{1}))) {
            return false;
        }
    }
    return false;
}

} // namespace unsignedhx
