#include <gtest/gtest.h>

#include <chrono>
#include <random>

#include "engine/Public/Library/SearchEngine.h"

using namespace unsignedhx;

namespace {
    Track T(std::string Id, std::string Title, std::string Artist, std::string Album = {}) {
        Track Out;
        Out.VideoId = std::move(Id);
        Out.Title = std::move(Title);
        Out.Artists.push_back({"", std::move(Artist)});
        Out.Album.Name = std::move(Album);
        return Out;
    }

    std::vector<Playlist> Library() {
        Playlist Liked;
        Liked.Id = "LM";
        Liked.Tracks = {
            T("aaaaaaaaaa1", "Halo", "Beyoncé", "I Am... Sasha Fierce"),
            T("aaaaaaaaaa2", "Come Together", "TheBeatles", "Abbey Road"),
            T("aaaaaaaaaa3", "Bohemian Rhapsody", "Queen", "A Night at the Opera"),
            T("aaaaaaaaaa4", "Queen of the Night", "Some Artist", "Halo Sessions"),
        };
        Playlist Mix;
        Mix.Id = "PLmix";
        Mix.Tracks = {
            T("aaaaaaaaaa3", "Bohemian Rhapsody", "Queen", "A Night at the Opera"),
            T("bbbbbbbbbb1", "Rhapsody in Blue", "Gershwin", "Classics"),
        };
        return {Liked, Mix};
    }
} // namespace

TEST(SearchEngine, TokeniseFoldsCaseDiacriticsCamelCaseAndStopWords) {
    EXPECT_EQ(SearchEngine::Tokenise("Beyoncé"), (std::vector<std::string>{"beyonce"}));
    EXPECT_EQ(SearchEngine::Tokenise("TheBeatles"), (std::vector<std::string>{"beatles"})) << "camel split, 'the' dropped";
    EXPECT_EQ(SearchEngine::Tokenise("A Night at the Opera"), (std::vector<std::string>{"at", "night", "opera"}));
    EXPECT_EQ(SearchEngine::Tokenise("Mötley Crüe!!"), (std::vector<std::string>{"crue", "motley"}));
    EXPECT_EQ(SearchEngine::Tokenise("ＦＵＬＬ ｗｉｄｔｈ"), (std::vector<std::string>{"full", "width"})) << "NFKD compatibility folding";
    EXPECT_TRUE(SearchEngine::Tokenise("...").empty());
}

TEST(SearchEngine, LevenshteinWithCap) {
    EXPECT_EQ(SearchEngine::Levenshtein("rhapsody", "rapsody", 2), 1);
    EXPECT_EQ(SearchEngine::Levenshtein("kitten", "sitting", 3), 3);
    EXPECT_EQ(SearchEngine::Levenshtein("abc", "xyzxyz", 2), 3) << "cap+1 when exceeded";
    // Each row's minimum stays within the cap but the final distance (4) is above it.
    EXPECT_EQ(SearchEngine::Levenshtein("aa", "bbbb", 2), 3) << "cap+1 when the last cell exceeds the cap";
    EXPECT_EQ(SearchEngine::Levenshtein("ab", "ba", 1), 2);
    EXPECT_EQ(SearchEngine::Levenshtein("", "", 0), 0);
}

TEST(SearchEngine, TitleOutranksAlbumAndAccentsDontMatter) {
    const auto Lists = Library();
    SearchEngine Engine(Lists);
    const auto Hits = Engine.SearchInScope("halo", "LM");
    ASSERT_GE(Hits.size(), 2u);
    EXPECT_EQ(Hits[0].Item->Title, "Halo") << "title match (3.0) beats album match (1.0)";
    EXPECT_EQ(Hits[1].Item->Title, "Queen of the Night");
    EXPECT_EQ(Engine.SearchInScope("beyonce", "LM").at(0).Item->Title, "Halo");
}

TEST(SearchEngine, PrefixMatchesTheTokenBeingTyped) {
    const auto Lists = Library();
    SearchEngine Engine(Lists);
    EXPECT_EQ(Engine.SearchInScope("bohem", "LM").at(0).Item->VideoId, "aaaaaaaaaa3");
    EXPECT_EQ(Engine.SearchInScope("come tog", "LM").at(0).Item->Title, "Come Together");
    // Earlier tokens must match exactly: "tog come" doesn't treat "tog" as a prefix.
    const auto Strict = Engine.SearchInScope("tog come", "LM");
    ASSERT_FALSE(Strict.empty());
    EXPECT_EQ(Strict.at(0).Item->Title, "Come Together"); // still found via the exact "come"
}

TEST(SearchEngine, FuzzyMatchesTyposButNotShortTokens) {
    const auto Lists = Library();
    SearchEngine Engine(Lists);
    EXPECT_EQ(Engine.SearchInScope("rapsody", "LM").at(0).Item->VideoId, "aaaaaaaaaa3") << "1 edit on a 7-char token";
    EXPECT_TRUE(Engine.SearchInScope("hal", "PLmix").empty()) << "short tokens never fuzzy-match";
}

TEST(SearchEngine, ScopeAndLibraryWideDedupe) {
    const auto Lists = Library();
    SearchEngine Engine(Lists);
    const auto Scoped = Engine.SearchInScope("rhapsody", "PLmix");
    ASSERT_EQ(Scoped.size(), 2u);
    EXPECT_EQ(Scoped[0].PlaylistId, "PLmix");
    const auto Wide = Engine.SearchLibraryWide("rhapsody");
    ASSERT_EQ(Wide.size(), 2u) << "Bohemian Rhapsody appears in two playlists but is returned once";
    EXPECT_TRUE(Engine.SearchInScope("rhapsody", "PLnone").empty());
    EXPECT_TRUE(Engine.SearchInScope("   ", "LM").empty());
}

TEST(SearchEngine, FiftyThousandTracksUnderBudget) {
    std::mt19937 Random(42);
    const std::vector<std::string> Words = {"love", "night", "summer", "dance", "heart", "fire", "dream", "blue", "city", "light",
                                            "rain", "gold", "wild", "home", "star", "river", "echo", "ghost", "sugar", "velvet"};
    auto Word = [&] { return Words[Random() % Words.size()] + std::to_string(Random() % 500); };
    Playlist Big;
    Big.Id = "LM";
    Big.Tracks.reserve(50'000);
    for (int I = 0; I < 50'000; ++I) {
        Big.Tracks.push_back(T(std::to_string(I), Word() + " " + Word() + " " + Word(), Word(), Word()));
    }
    const std::vector<Playlist> Lists = {std::move(Big)};
    SearchEngine Engine(Lists);
    EXPECT_EQ(Engine.GetEntryCount(), 50'000u);

    const auto Start = std::chrono::steady_clock::now();
    constexpr int Queries = 50;
    for (int Q = 0; Q < Queries; ++Q) {
        (void)Engine.SearchLibraryWide(Word() + " " + Words[static_cast<std::size_t>(Q) % Words.size()].substr(0, 3));
    }
    const double PerQueryMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count() / Queries;
#ifdef NDEBUG
    EXPECT_LT(PerQueryMs, 5.0) << "doc §4.2 budget (release build)";
#else
    EXPECT_LT(PerQueryMs, 20.0) << "debug build: loose bound; the 5 ms budget is asserted in release";
#endif
    std::printf("SearchEngine: %.2f ms/query over 50k tracks\n", PerQueryMs);
}
