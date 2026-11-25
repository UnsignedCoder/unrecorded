#pragma once
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

namespace unsignedhx {
    /**
     * @brief Fixed-size worker pool for engine background work (HTTP, parsing, sync, prefetch).
     *
     * Every task receives a std::stop_token that is triggered when the pool shuts
     * down, so long-running work (library sync, downloads) can stop cooperatively
     * instead of blocking app exit.
     *
     * @note Real-time audio never runs here. The audio callback thread is owned by
     *       the output device, and this pool only feeds its buffers.
     * @see EventBus (results usually come back to the UI as published events)
     */
    class TaskPool {
    public:
        /**
         * @brief Starts the workers.
         * @param WorkerCount Number of threads; 0 picks max(2, hardware_concurrency / 2).
         */
        explicit TaskPool(std::size_t WorkerCount = 0);

        /** @brief Requests stop, drains nothing further, and joins every worker. */
        ~TaskPool();

        TaskPool(const TaskPool&) = delete;
        TaskPool& operator=(const TaskPool&) = delete;

        /**
         * @brief Queues a callable `R(std::stop_token)` and returns a future for its result.
         * @param Task Work to run on a worker thread. Check the token in long loops.
         * @return Future that becomes ready when the task finishes. If the pool shuts down
         *         first, the task never runs and the future reports broken_promise.
         */
        template <typename F>
        auto Submit(F&& Task) -> std::future<std::invoke_result_t<F, std::stop_token>> {
            using R = std::invoke_result_t<F, std::stop_token>;
            auto Packaged = std::make_shared<std::packaged_task<R(std::stop_token)>>(std::forward<F>(Task));
            std::future<R> Future = Packaged->get_future();
            {
                std::scoped_lock Lock(Mutex);
                Queue.emplace_back([Packaged](std::stop_token Token) { (*Packaged)(Token); });
            }
            WakeUp.notify_one();
            return Future;
        }

        /** @brief Number of worker threads. */
        std::size_t GetWorkerCount() const { return Workers.size(); }

    private:
        /** Worker body: waits for tasks until a stop is requested. */
        void WorkerLoop(std::stop_token Token);

        /** Guards Queue. */
        std::mutex Mutex;
        /** Signals workers that the queue has work or stop was requested. */
        std::condition_variable_any WakeUp;
        /** Pending tasks, FIFO. */
        std::deque<std::function<void(std::stop_token)>> Queue;
        /** Shared stop source handed to every task as its token. */
        std::stop_source StopSource;
        /** Worker threads (declared last, so they're joined before the members above are destroyed). */
        std::vector<std::jthread> Workers;
    };
} // namespace unsignedhx
