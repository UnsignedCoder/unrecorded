#pragma once
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief A data file that belongs to one identity at a time, written from shared state
     *        (the queue and its resume point): a write and a rebind never interleave.
     *
     * Own-code review 2026-11-28 (ADR-0225): the queue was saved from the task pool (the
     * throttled resume save) while an account switch could move the file to the next identity.
     * A save that read the old account's queue and then the new account's path wrote one
     * account's queue into the other's `queue.json`, where the switch then loaded it. Here the
     * content is produced and written under the same lock that Rebind holds while it changes the
     * path and the state that goes with it.
     *
     * @note Thread-safe. Produce and Switch run with the lock held: they must not call back into
     *       this object.
     */
    class IdentityBoundFile {
    public:
        /** @brief The bound path (empty until the first Rebind). */
        std::filesystem::path GetPath() const;

        /**
         * @brief Binds File and runs Switch(File) under the same lock, so no Write sees the new
         *        path with the old state or the old path with the new state.
         */
        void Rebind(std::filesystem::path File, const std::function<void(const std::filesystem::path&)>& Switch = {});

        /**
         * @brief Calls Produce and writes its result atomically (WriteFileAtomic) to the bound
         *        path, all under the lock. Nothing is written while no path is bound.
         */
        Result<void> Write(const std::function<std::string()>& Produce);

    private:
        /** Serialises Write and Rebind. */
        mutable std::mutex Mutex;
        /** The bound file. */
        std::filesystem::path Path;
    };
} // namespace unsignedhx
