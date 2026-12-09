#pragma once
#include <chrono>
#include <functional>
#include <mutex>
#include <random>
#include <stop_token>

namespace unsignedhx {
    /**
     * @brief Token-bucket rate limiter with optional human-like jitter.
     *
     * Every InnerTube request goes through one of these, so the user's Premium
     * account never sends bot-like bursts. The Jam server design uses the same
     * algorithm for reaction and chat limits.
     *
     * @note The clock is injectable, so tests can step time without sleeping.
     * @see docs/engine/INNERTUBE.md (account-safety rules)
     */
    class RateLimiter {
    public:
        using Clock = std::chrono::steady_clock;
        using NowFunction = std::function<Clock::time_point()>;

        /**
         * @brief Configures the bucket.
         * @param InCapacity Burst size: tokens available when idle.
         * @param InRefillPerSecond Sustained rate.
         * @param InMaxJitter Upper bound of a random extra delay added by Acquire() (0 = none).
         * @param InNow Clock source; defaults to steady_clock::now.
         */
        RateLimiter(double InCapacity, double InRefillPerSecond, std::chrono::milliseconds InMaxJitter = std::chrono::milliseconds{0},
                    NowFunction InNow = [] { return Clock::now(); });

        /**
         * @brief Takes Tokens immediately if available. Never blocks.
         * @return True if the tokens were taken; false for a request the bucket can never
         *         satisfy (more than its capacity, negative or NaN).
         */
        bool TryAcquire(double Tokens = 1.0);

        /**
         * @brief Blocks until Tokens are available (plus random jitter), or the stop token fires.
         * @param Token Cancellation, usually the TaskPool token.
         * @return False if cancelled before the tokens were taken, and at once (no wait) for a
         *         request the bucket can never satisfy: more than its capacity, negative or NaN (ADR-0236).
         * @warning Sleeps the calling thread. Never call it on the UI or audio thread.
         */
        bool Acquire(const std::stop_token& Token, double Tokens = 1.0);

        /** @brief How long until Tokens would be available (zero if available now; milliseconds::max() if never). */
        std::chrono::milliseconds GetWaitTime(double Tokens = 1.0);

    private:
        /** True if the bucket can ever hold Tokens: 0 <= Tokens <= Capacity (NaN is not). Capacity is fixed, so no lock. */
        bool IsSatisfiable(double Tokens) const;

        /** Adds tokens for the time elapsed since the last refill. Caller holds Mutex. */
        void Refill();

        /** Guards the bucket state. */
        std::mutex Mutex;
        /** Maximum tokens (burst). */
        double Capacity;
        /** Tokens added per second. */
        double RefillPerSecond;
        /** Current tokens. */
        double Available;
        /** Last time Refill() ran. */
        Clock::time_point LastRefill;
        /** Upper bound for random extra delay in Acquire(). */
        std::chrono::milliseconds MaxJitter;
        /** Clock source (injectable for tests). */
        NowFunction Now;
        /** Jitter RNG. */
        std::mt19937 Random{std::random_device{}()};
    };
} // namespace unsignedhx
