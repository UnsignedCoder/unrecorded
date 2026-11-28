#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Migration/MigrationTypes.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief Scores YouTube Music search results against a source (Spotify) song (ADR-0193).
     *
     * Pure functions, no network. The migration searches YouTube Music once per song (songs
     * filter), then Classify() picks a verdict:
     *
     * | Signal | Weight | How |
     * |---|---|---|
     * | Title | 0.45 | normalised titles: exact 1.0, else token overlap blended with edit distance |
     * | Artist | 0.30 | share of source artists found among the candidate's artists (primary artist counts double) |
     * | Duration | 0.15 | within 3 s 1.0, 8 s 0.7, 20 s 0.3, else 0; unknown on either side 0.5 |
     * | Album | 0.05 | normalised album equal or containing |
     * | Explicit | 0.05 | equal 1.0, differ 0.0, unknown 0.5 |
     *
     * Version tags (live, remix, acoustic, instrumental, karaoke, demo, cover, slowed, sped up,
     * a cappella) must agree: a tag on one side only costs 0.25, so "Song (Live)" never matches
     * "Song" with confidence. Normalisation case-folds and strips diacritics like the library
     * SearchEngine, drops "feat./ft./with" credits, remaster and edition suffixes ("- 2011
     * Remaster", "(Remastered 2009)", "(Deluxe Edition)", "- Radio Edit" kept as a tag-free
     * variant), and punctuation.
     *
     * Verdict: best score >= 0.80 and at least 0.04 ahead of the runner-up (or the runner-up is
     * the same song) is Matched; best >= 0.50 is Uncertain (the user picks from the candidates);
     * below that NotFound (the candidates are still kept so the user can pick one anyway).
     *
     * @note Thread-safe (stateless).
     */
    namespace TrackMatcher {
        /** Score at or above which a unique best candidate is Matched. */
        inline constexpr double MatchedThreshold = 0.80;
        /** Score at or above which the best candidate is offered for review (Uncertain). */
        inline constexpr double UncertainThreshold = 0.50;
        /** Lead the best candidate needs over the runner-up to be Matched. */
        inline constexpr double MinimumLead = 0.04;

        /** @brief Title for comparison: folded, credits and edition suffixes removed, version tags removed, punctuation collapsed. */
        std::string NormaliseTitle(std::string_view Title);
        /** @brief Artist for comparison: folded, "the " prefix and punctuation removed. */
        std::string NormaliseArtist(std::string_view Artist);
        /** @brief Version tags present in a title ("live", "remix", "acoustic", ...), sorted, unique. */
        std::vector<std::string> VersionTags(std::string_view Title);
        /** @brief Splits "A, B & C feat. D" into artist names (YouTube Music joins credits like that). */
        std::vector<std::string> SplitArtists(std::string_view Credits);

        /**
         * @brief Similarity of Candidate to Source, 0..1 (table above).
         * @param Source The song to find.
         * @param Candidate A YouTube Music search result.
         */
        double Score(const SourceTrack& Source, const Track& Candidate);

        /**
         * @brief The verdict for Source over a list of search results.
         * @param Source The song to find.
         * @param Results Search results (non-songs and rows without a valid video id are ignored).
         * @return Confidence, VideoId (Matched only) and the top 5 candidates, best first.
         */
        MatchOutcome Classify(const SourceTrack& Source, const std::vector<Track>& Results);

        /** @brief The query sent to YouTube Music search: "<title> <primary artist>" with credits removed, at most 150 bytes. */
        std::string SearchQuery(const SourceTrack& Source);

        /** @brief A YouTube Music song as a SourceTrack (the reverse direction of the sync: YouTube Music to Spotify). */
        SourceTrack FromYtm(const Track& Song);
    } // namespace TrackMatcher
} // namespace unsignedhx
