#include "engine/Public/Core/TaskPool.h"

#include <algorithm>

namespace unsignedhx {

TaskPool::TaskPool(std::size_t WorkerCount) {
    if (WorkerCount == 0) {
        WorkerCount = std::max<std::size_t>(2, std::thread::hardware_concurrency() / 2);
    }
    Workers.reserve(WorkerCount);
    for (std::size_t Index = 0; Index < WorkerCount; ++Index) {
        Workers.emplace_back([this](std::stop_token) { WorkerLoop(StopSource.get_token()); });
    }
}

TaskPool::~TaskPool() {
    StopSource.request_stop();
    WakeUp.notify_all();
    // jthread destructors join; workers exit as soon as they see the stop request.
    Workers.clear();
}

void TaskPool::WorkerLoop(const std::stop_token Token) {
    while (true) {
        std::function<void(std::stop_token)> Task;
        {
            std::unique_lock Lock(Mutex);
            // condition_variable_any wakes on the stop token too, so shutdown never waits for a notify.
            WakeUp.wait(Lock, Token, [this] { return !Queue.empty(); });
            if (Token.stop_requested()) {
                return;
            }
            Task = std::move(Queue.front());
            Queue.pop_front();
        }
        Task(Token);
    }
}

} // namespace unsignedhx
