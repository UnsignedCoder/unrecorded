#include "engine/Public/Library/SearchEngine.h"

#include <algorithm>
#include <array>
#include <unordered_set>

#include <windows.h>

namespace unsignedhx {

namespace {
    constexpr std::array<std::string_view, 5> StopWords = {"the", "a", "an", "of", "and"};

    std::wstring Widen(const std::string_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
        std::wstring Out(static_cast<std::size_t>(Size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
        return Out;
    }

    std::string Narrow(const std::wstring_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0, nullptr, nullptr);
        std::string Out(static_cast<std::size_t>(Size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size, nullptr, nullptr);
        return Out;
    }

    bool IsCombiningMark(const wchar_t C) {
        return (C >= 0x0300 && C <= 0x036F) || (C >= 0x1AB0 && C <= 0x1AFF) || (C >= 0x1DC0 && C <= 0x1DFF) || (C >= 0x20D0 && C <= 0x20FF) ||
               (C >= 0xFE20 && C <= 0xFE2F);
    }

    /** Inserts spaces at ASCII lower→Upper boundaries ("TheBeatles" → "The Beatles"). */
    std::string SplitCamelCase(const std::string_view Text) {
        std::string Out;
        Out.reserve(Text.size() + 8);
        for (std::size_t I = 0; I < Text.size(); ++I) {
            const char C = Text[I];
            if (I > 0 && C >= 'A' && C <= 'Z' && Text[I - 1] >= 'a' && Text[I - 1] <= 'z') {
                Out += ' ';
            }
            Out += C;
        }
        return Out;
    }

    bool IsSeparator(const unsigned char Byte) {
        // ASCII non-alphanumerics separate tokens; bytes >= 0x80 belong to UTF-8 letters (kept).
        return Byte < 0x80 && !((Byte >= 'a' && Byte <= 'z') || (Byte >= '0' && Byte <= '9'));
    }
} // namespace

std::string SearchEngine::Normalise(const std::string_view Text) {
    std::wstring Wide = Widen(Text);
    if (Wide.empty()) {
        return {};
    }
    // NFKD decomposes accented letters into base + combining mark (é → e + ◌́), and
    // compatibility forms (ﬁ → fi, full-width → ASCII).
    const int DecomposedSize = NormalizeString(NormalizationKD, Wide.c_str(), static_cast<int>(Wide.size()), nullptr, 0);
    std::wstring Decomposed(static_cast<std::size_t>(std::max(DecomposedSize, 0)), L'\0');
    const int Written = DecomposedSize > 0
        ? NormalizeString(NormalizationKD, Wide.c_str(), static_cast<int>(Wide.size()), Decomposed.data(), DecomposedSize)
        : 0;
    if (Written > 0) {
        Decomposed.resize(static_cast<std::size_t>(Written));
    } else {
        Decomposed = Wide; // invalid UTF-16 sequences: fall back to the raw text
    }
    std::erase_if(Decomposed, IsCombiningMark);
    // Locale-aware linguistic lower-casing (handles non-Latin scripts too).
    const int LowerSize = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING, Decomposed.c_str(),
                                        static_cast<int>(Decomposed.size()), nullptr, 0, nullptr, nullptr, 0);
    std::wstring Lower(static_cast<std::size_t>(std::max(LowerSize, 0)), L'\0');
    if (LowerSize > 0) {
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING, Decomposed.c_str(), static_cast<int>(Decomposed.size()),
                      Lower.data(), LowerSize, nullptr, nullptr, 0);
    } else {
        Lower = Decomposed;
    }
    return Narrow(Lower);
}

std::vector<std::string> SearchEngine::Tokenise(const std::string_view Text) {
    const std::string Normal = Normalise(SplitCamelCase(Text));
    std::vector<std::string> Tokens;
    std::size_t Start = 0;
    for (std::size_t I = 0; I <= Normal.size(); ++I) {
        if (I == Normal.size() || IsSeparator(static_cast<unsigned char>(Normal[I]))) {
            if (I > Start) {
                std::string Token = Normal.substr(Start, I - Start);
                if (std::ranges::find(StopWords, Token) == StopWords.end()) {
                    Tokens.push_back(std::move(Token));
                }
            }
            Start = I + 1;
        }
    }
    std::ranges::sort(Tokens);
    Tokens.erase(std::unique(Tokens.begin(), Tokens.end()), Tokens.end());
    return Tokens;
}

int SearchEngine::Levenshtein(const std::string_view A, const std::string_view B, const int Cap) {
    if (std::abs(static_cast<int>(A.size()) - static_cast<int>(B.size())) > Cap) {
        return Cap + 1;
    }
    std::vector<int> Prev(B.size() + 1);
    std::vector<int> Cur(B.size() + 1);
    for (std::size_t J = 0; J <= B.size(); ++J) {
        Prev[J] = static_cast<int>(J);
    }
    for (std::size_t I = 1; I <= A.size(); ++I) {
        Cur[0] = static_cast<int>(I);
        int RowMin = Cur[0];
        for (std::size_t J = 1; J <= B.size(); ++J) {
            const int Cost = A[I - 1] == B[J - 1] ? 0 : 1;
            Cur[J] = std::min({Prev[J] + 1, Cur[J - 1] + 1, Prev[J - 1] + Cost});
            RowMin = std::min(RowMin, Cur[J]);
        }
        if (RowMin > Cap) {
            return Cap + 1; // every path already exceeds the cap
        }
        std::swap(Prev, Cur);
    }
    // Every row can stay within the cap while the last cell ends above it ("aa" vs "bbbb", cap 2:
    // distance 4), so clamp: callers rely on Cap + 1 meaning "over the cap".
    return std::min(Prev[B.size()], Cap + 1);
}

SearchEngine::SearchEngine(const std::vector<Playlist>& Playlists) {
    for (const Playlist& List : Playlists) {
        for (std::size_t Position = 0; Position < List.Tracks.size(); ++Position) {
            const Track& T = List.Tracks[Position];
            const auto EntryIndex = static_cast<std::uint32_t>(Entries.size());
            Entries.push_back({&T, List.Id, static_cast<int>(Position)});
            const auto AddField = [&](const std::string_view Text, const Field Where) {
                for (std::string& Token : Tokenise(Text)) {
                    Index[std::move(Token)].push_back({EntryIndex, Where});
                }
            };
            AddField(T.Title, Field::Title);
            for (const ArtistRef& A : T.Artists) {
                AddField(A.Name, Field::Artist);
            }
            AddField(T.Album.Name, Field::Album);
        }
    }
    SortedTokens.reserve(Index.size());
    for (const auto& [Token, Postings] : Index) {
        SortedTokens.push_back(Token);
    }
    std::ranges::sort(SortedTokens);
}

std::vector<SearchHit> SearchEngine::Run(const std::string_view Query, const std::string* ScopeFilter, const bool bDedupe, const std::size_t MaxResults) const {
    // Keep query order for "last token is being typed" (Tokenise sorts, so tokenise per word).
    const std::string Normal = Normalise(SplitCamelCase(Query));
    std::vector<std::string> QueryTokens;
    {
        std::size_t Start = 0;
        for (std::size_t I = 0; I <= Normal.size(); ++I) {
            if (I == Normal.size() || IsSeparator(static_cast<unsigned char>(Normal[I]))) {
                if (I > Start) {
                    std::string Token = Normal.substr(Start, I - Start);
                    if (std::ranges::find(StopWords, Token) == StopWords.end()) {
                        QueryTokens.push_back(std::move(Token));
                    }
                }
                Start = I + 1;
            }
        }
    }
    if (QueryTokens.empty()) {
        return {};
    }

    static constexpr float FieldWeight[] = {3.0f, 2.0f, 1.0f};
    // Flat per-(entry, query token) best scores, so a token matching title AND artist counts
    // once. One allocation per query instead of one per candidate (perf: 83 ms -> see test).
    const std::size_t TokenCount = QueryTokens.size();
    std::vector<float> Scores(Entries.size() * TokenCount, 0.0f);
    std::vector<std::uint32_t> Touched;
    std::vector<bool> IsTouched(Entries.size(), false);
    const auto Credit = [&](const std::uint32_t EntryIndex, const std::size_t TokenIndex, const float Score) {
        if (ScopeFilter && Entries[EntryIndex].PlaylistId != *ScopeFilter) {
            return;
        }
        float& Slot = Scores[EntryIndex * TokenCount + TokenIndex];
        Slot = std::max(Slot, Score);
        if (!IsTouched[EntryIndex]) {
            IsTouched[EntryIndex] = true;
            Touched.push_back(EntryIndex);
        }
    };

    for (std::size_t Q = 0; Q < QueryTokens.size(); ++Q) {
        const std::string& Token = QueryTokens[Q];
        const bool bLast = (Q + 1 == QueryTokens.size());
        bool bMatched = false;
        // Exact and (for the token being typed) prefix matches via the sorted token list.
        auto It = std::ranges::lower_bound(SortedTokens, Token);
        for (; It != SortedTokens.end() && It->starts_with(Token); ++It) {
            const bool bExact = (*It == Token);
            if (!bExact && !bLast) {
                break; // only the last (in-progress) query token may prefix-match
            }
            bMatched = true;
            for (const Posting& P : Index.at(*It)) {
                Credit(P.EntryIndex, Q, FieldWeight[static_cast<int>(P.Where)] * (bExact ? 1.0f : 1.5f));
            }
            if (bExact && !bLast) {
                break;
            }
        }
        if (bMatched) {
            continue;
        }
        // Fuzzy fallback for misspellings.
        const int Cap = std::min(2, static_cast<int>(Token.size()) / 3);
        if (Cap == 0) {
            continue;
        }
        for (const std::string& Candidate : SortedTokens) {
            if (Levenshtein(Token, Candidate, Cap) <= Cap) {
                for (const Posting& P : Index.at(Candidate)) {
                    Credit(P.EntryIndex, Q, FieldWeight[static_cast<int>(P.Where)] * 0.6f);
                }
            }
        }
    }

    // Rank cheap (index, score) pairs first; build full hits only for the winners.
    struct Ranked {
        std::uint32_t EntryIndex;
        float Score;
    };
    std::vector<Ranked> Candidates;
    Candidates.reserve(Touched.size());
    for (const std::uint32_t EntryIndex : Touched) {
        float Total = 0;
        for (std::size_t Q = 0; Q < TokenCount; ++Q) {
            Total += Scores[EntryIndex * TokenCount + Q];
        }
        Candidates.push_back({EntryIndex, Total});
    }
    const auto Better = [this](const Ranked& A, const Ranked& B) {
        return A.Score != B.Score ? A.Score > B.Score : Entries[A.EntryIndex].Position < Entries[B.EntryIndex].Position;
    };
    // Library-wide results can contain the same track from several playlists: keep extra
    // headroom before de-duplicating so we still return MaxResults unique tracks.
    const std::size_t Keep = std::min(Candidates.size(), bDedupe ? MaxResults * 8 : MaxResults);
    std::partial_sort(Candidates.begin(), Candidates.begin() + static_cast<std::ptrdiff_t>(Keep), Candidates.end(), Better);
    Candidates.resize(Keep);

    std::vector<SearchHit> Hits;
    Hits.reserve(std::min(Keep, MaxResults));
    std::unordered_set<std::string_view> Seen;
    for (const Ranked& R : Candidates) {
        const Entry& E = Entries[R.EntryIndex];
        if (bDedupe && !Seen.insert(E.Item->VideoId).second) {
            continue;
        }
        Hits.push_back({E.Item, E.PlaylistId, E.Position, R.Score});
        if (Hits.size() == MaxResults) {
            break;
        }
    }
    return Hits;
}

std::vector<SearchHit> SearchEngine::SearchInScope(const std::string_view Query, const std::string_view PlaylistId, const std::size_t MaxResults) const {
    const std::string Scope(PlaylistId);
    return Run(Query, &Scope, false, MaxResults);
}

std::vector<SearchHit> SearchEngine::SearchLibraryWide(const std::string_view Query, const std::size_t MaxResults) const {
    return Run(Query, nullptr, true, MaxResults);
}

} // namespace unsignedhx
