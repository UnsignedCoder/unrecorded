#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief Where the queue came from (shown as "Playing from …"; drives radio continuation). */
    struct QueueContext {
        enum class Kind : std::uint8_t { None, Playlist, Album, Artist, Radio, Search, Single };
        Kind Type = Kind::None;
        std::string Id;            ///< Playlist/album/artist id
        std::string Title;         ///< Display title
        std::string RadioPlaylistId; ///< Watch playlist used for autoplay continuation ("RDAMVM…")
    };

    /** @brief One queue entry. ItemId is unique per insertion (the same song can appear twice). */
    struct QueueItem {
        Track Song;
        std::uint64_t ItemId = 0;
        bool bUserAdded = false;   ///< Came from "Play next"/"Add to queue" (vs. the context)
        std::string Source;        ///< "context", "user", "radio", "ai:<client>", "jam:<user>"
    };

    enum class RepeatMode : std::uint8_t { Off, All, One };

    /**
     * @brief A song's radio: the watch playlist `RDAMVM<videoId>` that YouTube Music's own
     *        "Start radio" plays (and continues) for that song.
     * @return Empty unless VideoId is an 11-character video id (A-Z, a-z, 0-9, `-`, `_`).
     */
    std::string RadioPlaylistFor(std::string_view VideoId);

    /**
     * @brief The play queue: ordered items, a current index, shuffle/repeat, persistence.
     *
     * Pure state, with no I/O and no audio. The playback controller asks it "what's next?" and
     * feeds the Player. Every mutation bumps Revision (QueueChanged event; MCP optimistic
     * concurrency in docs/ai/AI_AND_MCP.md).
     *
     * Shuffle is undoable: the original order is remembered and restored when shuffle is
     * turned off, with the current track staying current.
     *
     * @note Thread-safe (internal mutex). Copies are returned, never references.
     * @see docs/engine/QUEUE_AND_RADIO.md
     */
    class QueueModel {
    public:
        /** @brief Replaces the queue and starts at StartIndex. */
        void SetQueue(const std::vector<Track>& Tracks, std::size_t StartIndex, QueueContext Context);
        /** @brief Inserts right after the current item (after earlier "play next" items, keeping their order). */
        void PlayNext(const std::vector<Track>& Tracks, const std::string& Source = "user");
        /** @brief Appends at the end. */
        void AddToQueue(const std::vector<Track>& Tracks, const std::string& Source = "user");
        /**
         * @brief Adds more tracks of the context that is playing (a long playlist still loading
         *        its later batches). API v3.
         *
         * Only applies while the queue's context is still Type + ContextId; otherwise nothing
         * changes and it returns false. Unshuffled, the tracks go after the last context item
         * (before anything added with "Add to queue" or by a radio); shuffled, they're scattered
         * through the upcoming items, and turning shuffle off puts them back in playlist order.
         */
        bool ExtendContext(QueueContext::Kind Type, const std::string& ContextId, const std::vector<Track>& Tracks);
        /** @brief Appends radio/autoplay continuation results. */
        void AppendRadio(const std::vector<Track>& Tracks);
        bool Move(std::size_t From, std::size_t To);
        bool Remove(std::size_t Index);
        /** @brief Removes everything except the current item. */
        void ClearUpcoming();

        // --- Revision-checked writes for AI tools (AI_AND_MCP M3, API v9) ---

        /**
         * @brief Inserts Tracks among the upcoming items, atomically checking the revision first,
         *        so a stale AI view can't clobber the user's edits.
         * @param Tracks Tracks to insert, in order.
         * @param UpcomingOffset 0 = right after the current item, up to the number of upcoming items (= the end).
         * @param Source Queue source, `ai:<client id>`.
         * @param ExpectedRevision The revision the caller read.
         * @return The new items' ids (for undo), InvalidState if the revision moved, InvalidArgument if out of bounds.
         */
        Result<std::vector<std::uint64_t>> InsertUpcoming(const std::vector<Track>& Tracks, std::size_t UpcomingOffset, const std::string& Source,
                                                          std::uint64_t ExpectedRevision);
        /**
         * @brief Replaces every upcoming item with Tracks (the current item keeps playing), if the
         *        revision still matches.
         * @return InvalidState if the revision moved.
         */
        Result<void> ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, std::uint64_t ExpectedRevision);
        /**
         * @brief Removes the items with these ids (undo of an AI add). The current item is never removed.
         * @return How many were removed.
         */
        std::size_t RemoveItems(const std::vector<std::uint64_t>& ItemIds);
        bool JumpTo(std::size_t Index);

        /** @brief Advances (repeat aware). nullopt at the end with repeat Off. */
        std::optional<QueueItem> Next();
        /** @brief Steps back (wraps with repeat All). */
        std::optional<QueueItem> Previous();
        /**
         * @brief What Next() would return, without moving: the track a gapless or crossfaded
         *        transition pre-loads (ADR-0247). Repeat One: the current item again. Repeat All:
         *        the item after the current one, wrapping to the first. Off: the item after the
         *        current one, or nothing at the end. Shuffle needs no special case: shuffling
         *        reorders the items themselves, so "after the current one" is the shuffled order.
         */
        std::optional<QueueItem> PeekNext() const;
        /**
         * @brief Moves to the item with ItemId after a gapless or crossfaded transition made it
         *        audible: Next() if that is what Next() returns; otherwise (the queue was edited
         *        while it played in) wherever that item now is.
         * @return The item, or nothing if it is no longer in the queue (the queue is unchanged).
         */
        std::optional<QueueItem> AdvanceTo(std::uint64_t ItemId);

        void SetShuffle(bool bEnabled);
        void SetRepeat(RepeatMode Mode);
        bool IsShuffled() const;
        RepeatMode GetRepeat() const;

        std::optional<QueueItem> GetCurrent() const;
        std::size_t GetCurrentIndex() const;
        std::vector<QueueItem> GetItems() const;
        QueueContext GetContext() const;
        /** @brief Monotonic; bumps on every change. */
        std::uint64_t GetRevision() const;
        /** @brief True when few items remain and a radio context can provide more (autoplay). */
        bool NeedsMore(std::size_t Threshold = 3) const;

        nlohmann::json ToJson() const;
        /**
         * @brief Restores a persisted queue. Every field is type-checked first; any mismatch
         *        (a string where an array belongs, a bad track) yields an empty queue and
         *        SchemaViolation, so the caller can quarantine the file. Never throws.
         * @param Json Parsed queue.json.
         */
        Result<void> FromJson(const nlohmann::json& Json);

        /** @brief Deterministic shuffles for tests. */
        void SeedForTests(std::uint32_t Seed);

    private:
        std::uint64_t NextId() { return ++LastItemId; }
        /** Index Next() moves to, or nothing at the end (caller holds Mutex). */
        std::optional<std::size_t> NextIndexLocked() const;
        void Touch() { ++Revision; }

        mutable std::mutex Mutex;
        std::vector<QueueItem> Items;
        std::size_t Current = 0;
        QueueContext Context;
        bool bShuffled = false;
        RepeatMode Repeat = RepeatMode::Off;
        std::vector<std::uint64_t> OriginalOrder; ///< ItemIds before shuffling
        std::uint64_t LastItemId = 0;
        std::uint64_t Revision = 0;
        std::mt19937 Random{std::random_device{}()};
    };
} // namespace unsignedhx
