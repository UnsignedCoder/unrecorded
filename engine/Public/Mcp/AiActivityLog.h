#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace unsignedhx {
    /**
     * @brief One AI action as the activity panel shows it.
     *
     * `Detail` is app-written ("Added 3 songs", "Searched: …"). The only third-party or AI text
     * that ever appears is a `search_catalog` query (shown so the user sees exactly what was
     * searched, AI_AND_MCP B2/M12), already checked by IsPlainQuery. Tool arguments and results
     * are never stored or logged (m1).
     */
    struct AiActivityEntry {
        /** Unique, increasing. */
        std::uint64_t Id = 0;
        /** Unix seconds. */
        std::int64_t AtUtc = 0;
        /** Verified client id. */
        std::string ClientId;
        /** Verified display name. */
        std::string ClientDisplay;
        /** Tool name, or an MCP event ("connected", "paired", "disconnected"). */
        std::string Tool;
        /** "ok", "error", or a ConsentVerdict name. */
        std::string Outcome;
        /** App-written summary. */
        std::string Detail;
        /** True for an applied AI write that one-step undo can still revert. */
        bool bUndoable = false;
        /** True once undone. */
        bool bUndone = false;
    };

    /**
     * @brief The AI activity log behind the panel (plan 13.6): every tool call, consent outcome and
     *        connection event, newest last, capped at Capacity entries in memory.
     *
     * Kept in memory for the session only (ADR-0113): the `ai_actions` table in `listening.db`
     * is deferred so this branch doesn't change the recorder's schema while 5.9.6 does.
     *
     * @note Thread-safe. The change callback runs on the caller's thread (any thread).
     */
    class AiActivityLog {
    public:
        /** @brief Entries kept. */
        static constexpr std::size_t Capacity = 500;

        /** @brief Adds an entry and returns its id. */
        std::uint64_t Add(AiActivityEntry Entry);
        /** @brief Every entry, oldest first. */
        std::vector<AiActivityEntry> List() const;
        /** @brief Marks an entry undone (and no longer undoable). False if unknown. */
        bool MarkUndone(std::uint64_t Id);
        /** @brief Marks one entry not undoable (its undo record is gone). False if unknown or already not undoable. */
        bool MarkNotUndoable(std::uint64_t Id);
        /** @brief Removes every entry. */
        void Clear();
        /** @brief Called after every change (the Qt model refreshes). */
        void SetOnChanged(std::function<void()> Callback);

    private:
        /** Notifies outside the lock. */
        void Changed();

        /** Guards everything. */
        mutable std::mutex Mutex;
        /** Entries, oldest first. */
        std::deque<AiActivityEntry> Entries;
        /** Next id. */
        std::uint64_t NextId = 1;
        /** Change callback. */
        std::function<void()> OnChanged;
    };
} // namespace unsignedhx
