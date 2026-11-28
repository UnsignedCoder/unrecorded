#include "engine/Public/Migration/TrackMatcher.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "engine/Public/Library/SearchEngine.h"

namespace unsignedhx::TrackMatcher {

namespace {
    /** Words that mark a different recording when they appear in a bracket or after " - ". */
    constexpr std::string_view TagWords[] = {"live", "remix", "acoustic", "instrumental", "karaoke", "demo", "cover",
                                             "slowed", "sped up", "a cappella", "acapella", "reprise", "unplugged", "orchestral"};

    /** Segment words that are only packaging (removed without becoming a tag). */
    constexpr std::string_view CreditWords[] = {"feat", "ft.", "featuring", "with "};

    /** ASCII lower-case (Normalise already folded everything else). */
    bool IsAlnum(const unsigned char C) { return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C >= 0x80; }

    /** Collapses every run of non-alphanumeric ASCII into one space and trims; "&" reads as "and". */
    std::string Collapse(std::string_view Text) {
        std::string Out;
        bool bSpace = false;
        for (std::size_t I = 0; I < Text.size(); ++I) {
            const auto C = static_cast<unsigned char>(Text[I]);
            if (C == '&') {
                if (!Out.empty() && !bSpace) {
                    Out.push_back(' ');
                }
                Out += "and ";
                bSpace = true;
                continue;
            }
            if (C == '\'' || C == 0xE2) {
                // Apostrophes vanish (don't = dont); 0xE2 starts the curly quote U+2019, skip its 3 bytes.
                if (C == 0xE2 && I + 2 < Text.size() && static_cast<unsigned char>(Text[I + 1]) == 0x80 && static_cast<unsigned char>(Text[I + 2]) == 0x99) {
                    I += 2;
                    continue;
                }
                if (C == '\'') {
                    continue;
                }
            }
            if (IsAlnum(C)) {
                Out.push_back(static_cast<char>(C));
                bSpace = false;
            } else if (!Out.empty() && !bSpace) {
                Out.push_back(' ');
                bSpace = true;
            }
        }
        while (!Out.empty() && Out.back() == ' ') {
            Out.pop_back();
        }
        return Out;
    }

    /** Splits a folded title into its main part and its "segments": bracketed parts and the text after " - ". */
    void SplitTitle(const std::string& Folded, std::string& OutMain, std::vector<std::string>& OutSegments) {
        OutMain.clear();
        OutSegments.clear();
        int Depth = 0;
        std::string Segment;
        for (std::size_t I = 0; I < Folded.size(); ++I) {
            const char C = Folded[I];
            if (C == '(' || C == '[' || C == '{') {
                if (Depth == 0) {
                    Segment.clear();
                }
                ++Depth;
                continue;
            }
            if ((C == ')' || C == ']' || C == '}') && Depth > 0) {
                if (--Depth == 0) {
                    OutSegments.push_back(Segment);
                }
                continue;
            }
            if (Depth > 0) {
                Segment.push_back(C);
                continue;
            }
            // " - " and " – " (en dash, E2 80 93) start a suffix segment.
            const bool bDash = C == ' ' && I + 2 < Folded.size() && Folded[I + 1] == '-' && Folded[I + 2] == ' ';
            const bool bEnDash = C == ' ' && I + 4 < Folded.size() && static_cast<unsigned char>(Folded[I + 1]) == 0xE2 &&
                                 static_cast<unsigned char>(Folded[I + 2]) == 0x80 && static_cast<unsigned char>(Folded[I + 3]) == 0x93;
            if ((bDash || bEnDash) && !OutMain.empty()) {
                OutSegments.push_back(Folded.substr(I + (bDash ? 3 : 4)));
                break;
            }
            OutMain.push_back(C);
        }
        if (Depth > 0 && !Segment.empty()) {
            OutSegments.push_back(Segment); // an unclosed bracket still counts as a segment
        }
        // "Song feat. X" outside brackets: everything from the credit word on is a credit.
        for (const std::string_view Word : {std::string_view(" feat. "), std::string_view(" feat "), std::string_view(" ft. "), std::string_view(" featuring ")}) {
            if (const std::size_t At = OutMain.find(Word); At != std::string::npos && At > 0) {
                OutMain.resize(At);
            }
        }
    }

    /** Token set of a normalised string. */
    std::set<std::string> Tokens(const std::string& Text) {
        std::set<std::string> Out;
        std::size_t Start = 0;
        while (Start < Text.size()) {
            std::size_t End = Text.find(' ', Start);
            if (End == std::string::npos) {
                End = Text.size();
            }
            if (End > Start) {
                Out.insert(Text.substr(Start, End - Start));
            }
            Start = End + 1;
        }
        return Out;
    }

    double TitleSimilarity(const std::string& A, const std::string& B) {
        if (A.empty() || B.empty()) {
            return 0.0;
        }
        if (A == B) {
            return 1.0;
        }
        const std::set<std::string> Ta = Tokens(A);
        const std::set<std::string> Tb = Tokens(B);
        std::size_t Common = 0;
        for (const std::string& T : Ta) {
            Common += Tb.contains(T) ? 1 : 0;
        }
        const double Jaccard = static_cast<double>(Common) / static_cast<double>(Ta.size() + Tb.size() - Common);
        const int MaxLen = static_cast<int>(std::max(A.size(), B.size()));
        const int Distance = SearchEngine::Levenshtein(A, B, MaxLen);
        const double EditRatio = 1.0 - static_cast<double>(std::min(Distance, MaxLen)) / static_cast<double>(MaxLen);
        double Similarity = 0.5 * Jaccard + 0.5 * EditRatio;
        // One title wholly inside the other ("song" vs "song part 1"): close, not equal.
        if ((A.find(B) != std::string::npos || B.find(A) != std::string::npos) && std::min(A.size(), B.size()) >= 4) {
            Similarity = std::max(Similarity, 0.8);
        }
        return std::clamp(Similarity, 0.0, 1.0);
    }

    bool SameArtist(const std::string& A, const std::string& B) {
        if (A.empty() || B.empty()) {
            return false;
        }
        if (A == B) {
            return true;
        }
        // "beyonce" vs "beyonce knowles", "jay z" vs "jay-z" (both collapse to "jay z").
        const std::string& Short = A.size() < B.size() ? A : B;
        const std::string& Long = A.size() < B.size() ? B : A;
        return Short.size() >= 4 && Long.find(Short) != std::string::npos;
    }
} // namespace

std::string NormaliseTitle(const std::string_view Title) {
    const std::string Folded = SearchEngine::Normalise(Title);
    std::string Main;
    std::vector<std::string> Segments;
    SplitTitle(Folded, Main, Segments);
    std::string Collapsed = Collapse(Main);
    if (Collapsed.empty()) {
        Collapsed = Collapse(Folded); // a title that is only a bracket, e.g. "(untitled)"
    }
    return Collapsed;
}

std::string NormaliseArtist(const std::string_view Artist) {
    std::string Out = Collapse(SearchEngine::Normalise(Artist));
    if (Out.starts_with("the ") && Out.size() > 4) {
        Out.erase(0, 4);
    }
    return Out;
}

std::vector<std::string> VersionTags(const std::string_view Title) {
    const std::string Folded = SearchEngine::Normalise(Title);
    std::string Main;
    std::vector<std::string> Segments;
    SplitTitle(Folded, Main, Segments);
    std::set<std::string> Found;
    for (const std::string& Segment : Segments) {
        const std::string Clean = " " + Collapse(Segment) + " ";
        for (const std::string_view Word : TagWords) {
            if (Clean.find(" " + std::string(Word) + " ") != std::string::npos) {
                std::string Tag(Word);
                if (Tag == "acapella") {
                    Tag = "a cappella";
                }
                if (Tag == "unplugged") {
                    Tag = "acoustic";
                }
                Found.insert(Tag);
            }
        }
    }
    return {Found.begin(), Found.end()};
}

std::vector<std::string> SplitArtists(const std::string_view Credits) {
    std::vector<std::string> Out;
    std::string Current;
    const auto Flush = [&] {
        while (!Current.empty() && Current.back() == ' ') {
            Current.pop_back();
        }
        std::size_t Lead = 0;
        while (Lead < Current.size() && Current[Lead] == ' ') {
            ++Lead;
        }
        if (Lead < Current.size()) {
            Out.push_back(Current.substr(Lead));
        }
        Current.clear();
    };
    const std::string Text(Credits);
    for (std::size_t I = 0; I < Text.size(); ++I) {
        const char C = Text[I];
        if (C == ',' || C == '&') {
            Flush();
            continue;
        }
        // " feat. ", " ft. ", " x " and " and " separate credits too.
        bool bSeparator = false;
        for (const std::string_view Word : {std::string_view(" feat. "), std::string_view(" ft. "), std::string_view(" feat "), std::string_view(" x "), std::string_view(" and ")}) {
            if (Text.compare(I, Word.size(), Word) == 0) {
                Flush();
                I += Word.size() - 1;
                bSeparator = true;
                break;
            }
        }
        if (!bSeparator) {
            Current.push_back(C);
        }
    }
    Flush();
    return Out;
}

double Score(const SourceTrack& Source, const Track& Candidate) {
    // --- Title ---
    const double Title = TitleSimilarity(NormaliseTitle(Source.Title), NormaliseTitle(Candidate.Title));

    // --- Artists ---
    std::vector<std::string> SourceArtists;
    for (const std::string& Name : Source.Artists) {
        for (const std::string& Part : SplitArtists(Name)) {
            SourceArtists.push_back(NormaliseArtist(Part));
        }
    }
    std::vector<std::string> CandidateArtists;
    for (const ArtistRef& A : Candidate.Artists) {
        for (const std::string& Part : SplitArtists(A.Name)) {
            CandidateArtists.push_back(NormaliseArtist(Part));
        }
    }
    double Artist = 0.5; // unknown on either side
    if (!SourceArtists.empty() && !CandidateArtists.empty()) {
        const auto Found = [&](const std::string& Name) { return std::ranges::any_of(CandidateArtists, [&](const std::string& C) { return SameArtist(Name, C); }); };
        const bool bPrimary = Found(SourceArtists.front());
        const auto Shared = std::ranges::count_if(SourceArtists, Found);
        Artist = (bPrimary ? 0.6 : 0.0) + 0.4 * static_cast<double>(Shared) / static_cast<double>(SourceArtists.size());
        if (!bPrimary && Shared == 0) {
            // A credit of the source might sit in the candidate's title ("Song (feat. X)").
            const std::string CandidateTitle = Collapse(SearchEngine::Normalise(Candidate.Title));
            if (CandidateTitle.find(SourceArtists.front()) != std::string::npos && SourceArtists.front().size() >= 4) {
                Artist = 0.5;
            }
        }
    }

    // --- Duration ---
    double Duration = 0.5;
    if (Source.DurationMs > 0 && Candidate.DurationSeconds > 0) {
        const double Delta = std::abs(Source.DurationMs / 1000.0 - Candidate.DurationSeconds);
        Duration = Delta <= 3.0 ? 1.0 : Delta <= 8.0 ? 0.7 : Delta <= 20.0 ? 0.3 : 0.0;
    }

    // --- Album ---
    double Album = 0.5;
    if (!Source.Album.empty() && !Candidate.Album.Name.empty()) {
        const std::string A = NormaliseTitle(Source.Album);
        const std::string B = NormaliseTitle(Candidate.Album.Name);
        Album = (!A.empty() && (A == B || A.find(B) != std::string::npos || B.find(A) != std::string::npos)) ? 1.0 : 0.0;
    }

    // --- Explicit (only meaningful when the source knows: the API does, the export doesn't) ---
    double Explicit = 0.5;
    if (Source.DurationMs > 0) {
        Explicit = Source.bExplicit == Candidate.bExplicit ? 1.0 : 0.0;
    }

    double Total = 0.45 * Title + 0.30 * Artist + 0.15 * Duration + 0.05 * Album + 0.05 * Explicit;

    // --- Version tags must agree ---
    const std::vector<std::string> SourceTags = VersionTags(Source.Title);
    const std::vector<std::string> CandidateTags = VersionTags(Candidate.Title);
    if (SourceTags != CandidateTags) {
        Total -= 0.25;
    }
    return std::clamp(Total, 0.0, 1.0);
}

MatchOutcome Classify(const SourceTrack& Source, const std::vector<Track>& Results) {
    MatchOutcome Out;
    std::vector<MatchCandidate> Scored;
    std::set<std::string> Seen;
    for (const Track& T : Results) {
        if (!IsValidVideoId(T.VideoId) || !T.bIsAvailable || !Seen.insert(T.VideoId).second) {
            continue;
        }
        MatchCandidate C;
        C.VideoId = T.VideoId;
        C.Title = CleanText(T.Title);
        std::string Names;
        for (const ArtistRef& A : T.Artists) {
            Names += (Names.empty() ? "" : ", ") + A.Name;
        }
        C.Artists = CleanText(Names);
        C.Album = CleanText(T.Album.Name);
        C.DurationSeconds = T.DurationSeconds;
        C.bExplicit = T.bExplicit;
        C.Score = Score(Source, T);
        Scored.push_back(std::move(C));
    }
    std::ranges::stable_sort(Scored, [](const MatchCandidate& A, const MatchCandidate& B) { return A.Score > B.Score; });
    if (Scored.size() > 5) {
        Scored.resize(5);
    }
    Out.Candidates = Scored;
    if (Scored.empty()) {
        Out.Confidence = MatchConfidence::NotFound;
        return Out;
    }
    const MatchCandidate& Best = Scored.front();
    Out.Score = Best.Score;
    bool bClearLead = Scored.size() == 1 || Best.Score - Scored[1].Score >= MinimumLead;
    if (!bClearLead) {
        // The runner-up is the same song (an explicit and a clean upload, or a re-release) when
        // title and artists are equal after normalisation: still a confident match.
        bClearLead = NormaliseTitle(Best.Title) == NormaliseTitle(Scored[1].Title) && NormaliseArtist(Best.Artists) == NormaliseArtist(Scored[1].Artists);
    }
    if (Best.Score >= MatchedThreshold && bClearLead) {
        Out.Confidence = MatchConfidence::Matched;
        Out.VideoId = Best.VideoId;
    } else if (Best.Score >= UncertainThreshold) {
        Out.Confidence = MatchConfidence::Uncertain;
    } else {
        Out.Confidence = MatchConfidence::NotFound;
    }
    return Out;
}

std::string SearchQuery(const SourceTrack& Source) {
    // Keep the original casing and words YouTube Music indexes, minus credits and packaging.
    std::string Title;
    int Depth = 0;
    std::string Segment;
    const auto IsPackaging = [](std::string Text) {
        for (char& C : Text) {
            C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
        }
        for (const std::string_view Word : CreditWords) {
            if (Text.find(Word) != std::string::npos) {
                return true;
            }
        }
        return Text.find("remaster") != std::string::npos || Text.find("edition") != std::string::npos || Text.find("deluxe") != std::string::npos ||
               Text.find("bonus") != std::string::npos || Text.find("mono") != std::string::npos || Text.find("stereo") != std::string::npos;
    };
    for (const char C : Source.Title) {
        if (C == '(' || C == '[') {
            if (Depth++ == 0) {
                Segment.clear();
            }
            continue;
        }
        if ((C == ')' || C == ']') && Depth > 0) {
            if (--Depth == 0 && !IsPackaging(Segment)) {
                Title += "(" + Segment + ")";
            }
            continue;
        }
        (Depth > 0 ? Segment : Title).push_back(C);
    }
    if (const std::size_t Dash = Title.find(" - "); Dash != std::string::npos && IsPackaging(Title.substr(Dash))) {
        Title.resize(Dash);
    }
    std::string Query = CleanText(Title, 120);
    if (!Source.Artists.empty()) {
        const std::vector<std::string> Primary = SplitArtists(Source.Artists.front());
        Query += " " + CleanText(Primary.empty() ? Source.Artists.front() : Primary.front(), 60);
    }
    while (!Query.empty() && Query.back() == ' ') {
        Query.pop_back();
    }
    return CleanText(Query, 150);
}

SourceTrack FromYtm(const Track& Song) {
    SourceTrack T;
    T.Title = Song.Title;
    for (const ArtistRef& A : Song.Artists) {
        T.Artists.push_back(A.Name);
    }
    T.Album = Song.Album.Name;
    T.DurationMs = Song.DurationSeconds * 1000;
    T.bExplicit = Song.bExplicit;
    return T;
}

} // namespace unsignedhx::TrackMatcher
