#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief One search result. */
    struct SearchHit {
        const Track* Item = nullptr;  ///< Points into the engine's library snapshot (valid while it lives)
        std::string PlaylistId;       ///< Scope the hit came from ("LM" = liked songs)
        int Position = 0;             ///< Index in that playlist (tie-breaker, and for "play from here")
        double Score = 0.0;
    };

    /**
     * @brief Local, offline search over the user's library: the original design's
     *        playlist-scoped search (doc §4.2), which YouTube Music itself doesn't offer.
     *
     * Algorithm:
     * 1. **Tokenise:** split CamelCase, Unicode case-fold, strip diacritics (Beyoncé → beyonce),
     *    split on punctuation/whitespace, drop stop words (the, a, an, of, and).
     * 2. **Index:** inverted token → postings (track, field), built once per library load,
     *    plus a sorted token list for prefix range lookups.
     * 3. **Candidates:** tracks with any query token (exact, prefix, or fuzzy).
     * 4. **Score:** per query token, best field weight: title 3.0, artist 2.0, album 1.0.
     *    Exact match ×1.0, prefix match ×1.5 when the query token is the *last* token
     *    (as-you-type), fuzzy ×0.6.
     * 5. **Fuzzy:** Levenshtein, only for query tokens with no exact/prefix hit, threshold
     *    min(2, len/3) (1–3 chars must be exact, 4–8 allow 1 edit, longer allow 2).
     * 6. **Rank:** score desc, then playlist position.
     *
     * @note Immutable after construction, so safe for concurrent queries. Rebuild on library update.
     * @note CJK titles have no word spaces; they index as whole-run tokens and match by
     *       prefix. Substring matching for CJK is a planned refinement.
     * @see docs/engine/LIBRARY_AND_SEARCH.md
     */
    class SearchEngine {
    public:
        /**
         * @param Playlists Library scopes to index (liked songs as id "LM", plus playlists).
         *        Pointers into these must stay valid for the engine's lifetime.
         */
        explicit SearchEngine(const std::vector<Playlist>& Playlists);

        /** @brief Searches one playlist (or "LM" for liked songs). */
        std::vector<SearchHit> SearchInScope(std::string_view Query, std::string_view PlaylistId, std::size_t MaxResults = 50) const;

        /** @brief Searches every indexed playlist, de-duplicating tracks (best hit kept). */
        std::vector<SearchHit> SearchLibraryWide(std::string_view Query, std::size_t MaxResults = 50) const;

        /** @brief Number of indexed entries (track × playlist). */
        std::size_t GetEntryCount() const { return Entries.size(); }

        // --- Exposed for tests ---
        /** @brief Normalised, deduplicated tokens (stop words removed). */
        static std::vector<std::string> Tokenise(std::string_view Text);
        /** @brief Case-fold + diacritic strip, UTF-8 in/out. */
        static std::string Normalise(std::string_view Text);
        /** @brief Levenshtein distance with an early-exit cap (returns Cap+1 when exceeded). */
        static int Levenshtein(std::string_view A, std::string_view B, int Cap);

    private:
        enum class Field : std::uint8_t { Title, Artist, Album };

        struct Entry {
            const Track* Item;
            std::string PlaylistId;
            int Position;
        };
        struct Posting {
            std::uint32_t EntryIndex;
            Field Where;
        };

        std::vector<SearchHit> Run(std::string_view Query, const std::string* ScopeFilter, bool bDedupe, std::size_t MaxResults) const;

        std::vector<Entry> Entries;
        std::unordered_map<std::string, std::vector<Posting>> Index;
        std::vector<std::string> SortedTokens; ///< For prefix range queries
    };
} // namespace unsignedhx
