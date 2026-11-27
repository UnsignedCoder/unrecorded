#pragma once
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Stats/StatsService.h"

namespace unsignedhx {
    /** @brief One story card. All text is plain (no markup), already cleaned of invisible characters. */
    struct LinerNotesCard {
        /** Layout key for the UI: intro, minutes, top_artist, top_tracks, streak, best_day, personality, discovery, narrative, outro. */
        std::string Kind;
        /** Small line above the headline ("Top artist"). App-written. */
        std::string Eyebrow;
        /** The big line ("12,480 minutes", an artist name). */
        std::string Headline;
        /** One or two sentences. App-written, with stats and names filled in. */
        std::string Body;
        /** A ranked list (top tracks: "Title · Artist"). */
        std::vector<std::string> Items;
    };

    /** @brief A year's Liner Notes: the cards in order. */
    struct LinerNotesStory {
        /** Calendar year. */
        int Year = 0;
        /** "Your 2026 in music". */
        std::string Title;
        /** Cards in reading order. */
        std::vector<LinerNotesCard> Cards;
        /** Nothing was played that year (the UI shows an empty state instead). */
        bool bEmpty = true;
    };

    /**
     * @brief Liner Notes (plan 13.8, AI_AND_MCP §4): a year-in-review story built locally and
     *        deterministically from StatsService, with an optional AI narrative.
     *
     * The stats work without any AI. Only `plays` (through StatsService's rollups) count:
     * imported YouTube Music history (`imported_history`, ADR-0120) and incognito plays never
     * appear. Names and titles are third-party text: they go through UntrustedText::Clean and are
     * capped before they become card text.
     *
     * The narrative is optional and needs the assistant (enabled, provider consented). The stats
     * go to the model as quoted untrusted data with an app-written instruction, the reply is
     * reduced to plain text (CleanNarrative) and shown as one more card. It is never required
     * and never changes the numbers.
     *
     * "Liner Notes" is the neutral name (M16: "Wrapped" is Spotify's, "Recap" YouTube's).
     */
    class LinerNotes {
    public:
        /**
         * @brief The story for a year.
         * @param Summary StatsService::GetSummary(RangeForYear(Year)).
         * @param Year The year (for titles and dates).
         */
        static LinerNotesStory Build(const ListeningSummary& Summary, int Year);

        /** @brief The stats as data for the narrative (no ids, names cleaned and capped). */
        static nlohmann::json NarrativeData(const ListeningSummary& Summary, int Year);

        /** @brief The app-written instruction for the narrative request. */
        static std::string NarrativeInstruction(int Year);

        /** @brief The model's narrative as plain text: Markdown removed, invisible characters stripped, at most 900 bytes, no URLs. */
        static std::string CleanNarrative(std::string_view ModelText);

        /** @brief "March 14" for a local day number (days since 1970-01-01). */
        static std::string FormatDay(std::int64_t LocalDay);

        /** @brief "12,480" (thousands separators, ASCII). */
        static std::string FormatCount(std::int64_t Value);
    };
} // namespace unsignedhx
