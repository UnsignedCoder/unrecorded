#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "engine/Private/Library/Utf8procFold.h"
#include "engine/Public/Library/SearchEngine.h"

// 14.1.4: Android folds search text with utf8proc (Private/Library/Utf8procFold.cpp), Windows with
// NormalizeString + LCMapStringEx (Platform/Win/SearchNormalise.cpp). A library indexed on one
// and searched on the other doesn't exist (each device builds its own index), but the tests,
// docs and users expect "Beyoncé" to find "beyonce" the same way on both. These tests hold the
// two paths together: the search tests' own corpus and real-world names must fold to the same
// bytes, and a sweep over every code point reports where the two Unicode tables disagree.

using namespace unsignedhx;

namespace {
    std::string Utf8(const char32_t Code) {
        std::string Out;
        if (Code < 0x80) {
            Out += static_cast<char>(Code);
        } else if (Code < 0x800) {
            Out += static_cast<char>(0xC0 | (Code >> 6));
            Out += static_cast<char>(0x80 | (Code & 0x3F));
        } else if (Code < 0x10000) {
            Out += static_cast<char>(0xE0 | (Code >> 12));
            Out += static_cast<char>(0x80 | ((Code >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (Code & 0x3F));
        } else {
            Out += static_cast<char>(0xF0 | (Code >> 18));
            Out += static_cast<char>(0x80 | ((Code >> 12) & 0x3F));
            Out += static_cast<char>(0x80 | ((Code >> 6) & 0x3F));
            Out += static_cast<char>(0x80 | (Code & 0x3F));
        }
        return Out;
    }

    std::string Hex(const std::string& Text) {
        static constexpr char Digits[] = "0123456789abcdef";
        std::string Out;
        for (const unsigned char C : Text) {
            Out += Digits[C >> 4];
            Out += Digits[C & 0x0F];
        }
        return Out;
    }
} // namespace

TEST(SearchFoldParity, TheSearchCorpusAndRealNamesFoldTheSameOnBothPaths) {
    // SearchEngineTests' corpus first, then names and scripts a music library really holds.
    const std::vector<std::string> Corpus = {
        "Beyoncé", "TheBeatles", "A Night at the Opera", "Mötley Crüe!!", "ＦＵＬＬ ｗｉｄｔｈ", "...", "Halo", "I Am... Sasha Fierce",
        "Come Together", "Abbey Road", "Bohemian Rhapsody", "Queen of the Night", "Rhapsody in Blue", "Gershwin",
        "Sigur Rós", "Björk", "Måneskin", "Ólafur Arnalds", "Zoë Keating", "Dvořák", "Łona", "Ærsenal", "Søren", "Straße", "İstanbul",
        "ﬁnal ﬂight", "Ⅻ", "①②③", "™", "½", "Ǆemal", "ǅ", "Ỳ", "Ω", "Å", "ǈ", "ﬀ", "ẞ", "ΣΊΣΥΦΟΣ", "Ολυμπιακός", "Чайковский",
        "Ёлка", "Ґанок", "日本語の歌", "ｶﾀｶﾅ", "ガ", "한국어 노래", "BTS 방탄소년단", "العربية", "مُوسِيقَى", "हिन्दी गाना", "ไทย",
        "עִבְרִית", "Tiësto", "Café del Mar", "Señor", "Ça plane pour moi", "Ğ", "ő", "ű", "Ŵ", "🎵 Emoji 🎶", "a\xffb", "\xc3", "",
    };
    for (const std::string& Text : Corpus) {
        EXPECT_EQ(Hex(SearchFold::FoldWithUtf8proc(Text)), Hex(SearchEngine::Normalise(Text))) << "\"" << Text << "\"";
    }
    // The tokens the search tests assert, through the utf8proc path.
    EXPECT_EQ(SearchFold::FoldWithUtf8proc("Beyoncé"), "beyonce");
    EXPECT_EQ(SearchFold::FoldWithUtf8proc("Mötley Crüe!!"), "motley crue!!");
    EXPECT_EQ(SearchFold::FoldWithUtf8proc("ＦＵＬＬ ｗｉｄｔｈ"), "full width");
}

TEST(SearchFoldParity, EveryCodePointFoldsTheSameExceptWhereTheUnicodeTablesDiffer) {
    // Windows 11's normalisation and casing tables are an older Unicode than utf8proc 2.12.0's
    // (Unicode 17). Characters both know must fold the same; the count of the rest is bounded so
    // a change in either side shows up here.
    std::size_t Compared = 0;
    std::vector<std::string> Differences;
    for (char32_t Code = 1; Code <= 0x2FFFF; ++Code) {
        if ((Code >= 0xD800 && Code <= 0xDFFF) || (Code >= 0xE000 && Code <= 0xF8FF)) {
            continue; // surrogates aren't scalar values; private use has no mappings on either side
        }
        const std::string Text = Utf8(Code);
        ++Compared;
        const std::string Ours = SearchFold::FoldWithUtf8proc(Text);
        const std::string Theirs = SearchEngine::Normalise(Text);
        if (Ours != Theirs) {
            char Name[16];
            std::snprintf(Name, sizeof(Name), "U+%04X", static_cast<unsigned>(Code));
            Differences.push_back(std::string(Name) + " utf8proc " + Hex(Ours) + " windows " + Hex(Theirs));
        }
    }
    std::string Sample;
    for (std::size_t I = 0; I < Differences.size() && I < 60; ++I) {
        Sample += Differences[I] + "\n";
    }
    std::printf("SearchFoldParity: %zu code points compared, %zu differ\n%s", Compared, Differences.size(), Sample.c_str());
    EXPECT_TRUE(Differences.empty()) << Sample;
}
