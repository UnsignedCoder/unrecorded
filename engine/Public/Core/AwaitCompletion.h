#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <utility>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Blocks a worker thread until a callback-style command finishes (the migration worker
     *        drives Engine commands this way).
     *
     * Start receives the completion callback and must arrange for it to be called exactly once,
     * on any thread. The shared state outlives the wait, so a completion that arrives after the
     * waiter gave up is harmless.
     *
     * Wait ignores stop requests on purpose. Use it for mutations: reporting "cancelled" while the
     * edit still lands would make the next sync pass repeat it (a duplicate playlist).
     * WaitUnlessStopped is for reads, where dropping a late result costs nothing.
     *
     * @warning Never call these on the GUI or audio thread: they block.
     * @note Thread-safe: each call has its own state.
     * @see ADR-0234
     */
    class AwaitCompletion {
    public:
        /**
         * @brief Runs Start and waits for its outcome, however long it takes.
         * @param Start Receives the completion callback.
         * @return The command's outcome.
         */
        template <typename T, typename StartFn>
        static Result<T> Wait(StartFn&& Start) {
            return WaitUnlessStopped<T>(std::stop_token(), std::forward<StartFn>(Start));
        }

        /**
         * @brief Runs Start and waits for its outcome or for Token to be stopped.
         * @param Token Stop to give up waiting (the command itself keeps running).
         * @param Start Receives the completion callback.
         * @return The command's outcome, or ErrorCode::Cancelled when Token stopped first.
         */
        template <typename T, typename StartFn>
        static Result<T> WaitUnlessStopped(const std::stop_token& Token, StartFn&& Start) {
            struct Shared {
                /** Guards Outcome. */
                std::mutex Mutex;
                /** Wakes the waiter on the outcome or on Token. */
                std::condition_variable_any Cv;
                /** Set once by the completion. */
                std::optional<Result<T>> Outcome;
            };
            auto State = std::make_shared<Shared>();
            std::forward<StartFn>(Start)(std::function<void(Result<T>)>([State](Result<T> Outcome) {
                {
                    std::scoped_lock Lock(State->Mutex);
                    State->Outcome = std::move(Outcome);
                }
                State->Cv.notify_all();
            }));
            std::unique_lock Lock(State->Mutex);
            if (!State->Cv.wait(Lock, Token, [&State] { return State->Outcome.has_value(); })) {
                return MakeError(ErrorCode::Cancelled, "stopped while waiting for the command");
            }
            return std::move(*State->Outcome);
        }
    };
} // namespace unsignedhx
