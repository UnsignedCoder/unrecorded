#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace unsignedhx {
    /** @brief One side of a sync pair. */
    enum class SyncSide : std::uint8_t { YouTubeMusic, Spotify };

    /** @brief A song on one side, as the planner sees it. */
    struct SyncItem {
        /** Spotify track id, or YouTube Music video id. */
        std::string Id;
        /** For the preview (untrusted display text). */
        std::string Title;
        std::string Artists;
        /** YouTube Music playlist entry id (removal needs it); empty elsewhere. */
        std::string SetVideoId;
    };

    /** @brief The same song on both sides: the baseline is a list of these. */
    struct SyncLink {
        std::string SpotifyId;
        std::string VideoId;
        bool operator==(const SyncLink&) const = default;
    };

    /** @brief What a sync does to one side. */
    enum class SyncOp : std::uint8_t { AddToYtm, RemoveFromYtm, AddToSpotify, RemoveFromSpotify };

    /** @brief One change in a plan. */
    struct SyncChange {
        SyncOp Op = SyncOp::AddToYtm;
        std::string SpotifyId;
        std::string VideoId;
        /** YouTube Music entry id (RemoveFromYtm in a playlist). */
        std::string SetVideoId;
        /** Display text for the preview. */
        std::string Title;
        std::string Artists;
    };

    /** @brief A sync plan: what to change, and the baseline after it is applied (ADR-0195). */
    struct SyncPlan {
        /** Changes, adds first. */
        std::vector<SyncChange> Changes;
        /** The baseline once every change is applied. */
        std::vector<SyncLink> NewBaseline;
        /** Added on one side with no counterpart found on the other: listed, not applied (retried next time). */
        std::vector<SyncItem> UnmatchedFromSpotify;
        std::vector<SyncItem> UnmatchedFromYtm;
        /** Conflicts that a rule resolved (plain text, ours), for the preview. */
        std::vector<std::string> Notes;

        /** @brief Removals in the plan (either side). */
        int Removals() const;
        /** @brief Additions in the plan (either side). */
        int Additions() const;
    };

    /** @brief The mass-change guard's limits. */
    struct SyncGuardLimits {
        /** More removals than this always need the user's confirmation. */
        int MaxRemovals = 25;
        /** More than this share of the pair removed (when the pair has at least MinSizeForShare songs) needs it too. */
        double MaxRemovalShare = 0.10;
        /** Below this size only MaxRemovals applies (removing 3 of 10 songs is normal). */
        int MinSizeForShare = 20;
    };

    /** @brief Whether a plan may run without asking. */
    struct SyncGuardVerdict {
        /** True: pause the pair and show the plan for confirmation. */
        bool bTripped = false;
        /** Why (plain text, ours). */
        std::string Reason;
    };

    /**
     * @brief The two-way sync's decisions, as pure functions (ADR-0195).
     *
     * **Two-way** (PlanTwoWay): the baseline is the set of songs that were on both sides after the
     * last sync, as links (Spotify id, video id). Each poll compares each side with it:
     * - a linked song gone from one side is removed from the other; gone from both, the link goes;
     * - a song new on one side is looked up on the other (Map functions: the match cache, then a
     *   search) and added there; already there, it is just linked; not found, it is listed as
     *   unmatched and nothing is done.
     * Conflict rules:
     * - **add wins over remove**: if the same song is removed on one side and (re)added on the
     *   other in the same interval, nothing is removed and the song is kept on both;
     * - **both sides added** the same song: linked, no change;
     * - **both sides removed** it: the link is dropped, no change;
     * - an unmatched song never causes a removal.
     *
     * **Source of truth** (PlanFromSource, enabling sync without a migration): the other side is
     * made to match the source: songs missing there are added, songs only there are removed (after
     * one more lookup in the source's direction, so a song present under another id is kept).
     * After it is applied the pair becomes two-way with the resulting baseline.
     *
     * **Guard** (CheckGuard): more than MaxRemovals removals, more than MaxRemovalShare of the pair,
     * or any removal while one side reads as empty and the baseline isn't (a failed or partial
     * read must never wipe the other side) trips it: the pair pauses until the user confirms the
     * shown plan.
     */
    namespace SyncPlanner {
        /** @brief Maps an item to the other side's id; nullopt when no counterpart was found. May search. */
        using MapFn = std::function<std::optional<std::string>(const SyncItem&)>;

        SyncPlan PlanTwoWay(const std::vector<SyncLink>& Baseline, const std::vector<SyncItem>& Spotify, const std::vector<SyncItem>& Ytm,
                            const MapFn& SpotifyToYtm, const MapFn& YtmToSpotify);

        SyncPlan PlanFromSource(SyncSide Source, const std::vector<SyncItem>& Spotify, const std::vector<SyncItem>& Ytm, const MapFn& SpotifyToYtm,
                                const MapFn& YtmToSpotify);

        /**
         * @param PairSize Songs in the pair now (the larger side).
         * @param BaselineSize Links before this plan.
         * @param bOneSideEmpty One side read as empty.
         */
        SyncGuardVerdict CheckGuard(const SyncPlan& Plan, std::size_t PairSize, std::size_t BaselineSize, bool bOneSideEmpty, const SyncGuardLimits& Limits);

        /** @brief The plan that undoes Applied (inverse ops, reverse order). */
        std::vector<SyncChange> Inverse(const std::vector<SyncChange>& Applied);

        /** @brief "add_ytm", "remove_ytm", "add_spotify", "remove_spotify". */
        const char* OpName(SyncOp Op);
        nlohmann::json ToJson(const SyncChange& Change);
        std::optional<SyncChange> ChangeFromJson(const nlohmann::json& Json);
    } // namespace SyncPlanner
} // namespace unsignedhx
