#include <gtest/gtest.h>

#include <random>
#include <string>

#include "engine/Public/Lyrics/LrcParser.h"

using namespace unsignedhx;
using namespace unsignedhx::Lyrics;

TEST(LrcParser, StandardStampsInEveryPrecision) {
    const Document Doc = ParseLrc("[00:01]one\n[00:02.5]two\n[00:03.25]three\n[00:04.125]four\n[01:05:50]five\n", 70'000);
    ASSERT_TRUE(Doc.bSynced);
    ASSERT_EQ(Doc.Lines.size(), 5u);
    EXPECT_EQ(Doc.Lines[0].StartMs, 1'000);
    EXPECT_EQ(Doc.Lines[1].StartMs, 2'500);
    EXPECT_EQ(Doc.Lines[2].StartMs, 3'250);
    EXPECT_EQ(Doc.Lines[3].StartMs, 4'125);
    EXPECT_EQ(Doc.Lines[4].StartMs, 65'500) << "[mm:ss:xx] (colon before the hundredths) is accepted";
    EXPECT_EQ(Doc.Lines[0].Text, "one");
    EXPECT_FALSE(Doc.bWordTimed);
}

TEST(LrcParser, EndIsNextStartAndTrackEndForTheLast) {
    const Document Doc = ParseLrc("[00:10.00]a\n[00:12.00]b\n", 200'000);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    EXPECT_EQ(Doc.Lines[0].EndMs, 12'000);
    EXPECT_EQ(Doc.Lines[1].EndMs, 200'000);
    const Document Unknown = ParseLrc("[00:10.00]a\n", 0);
    EXPECT_EQ(Unknown.Lines[0].EndMs, 18'000) << "unknown duration: the last line holds for 8 s";
}

TEST(LrcParser, SeveralStampsOnOneLineAreSortedIntoPlace) {
    const Document Doc = ParseLrc("[00:05.00][00:20.00]Chorus\n[00:10.00]Verse\n", 30'000);
    ASSERT_EQ(Doc.Lines.size(), 3u);
    EXPECT_EQ(Doc.Lines[0].Text, "Chorus");
    EXPECT_EQ(Doc.Lines[1].Text, "Verse");
    EXPECT_EQ(Doc.Lines[2].Text, "Chorus");
    EXPECT_EQ(Doc.Lines[2].StartMs, 20'000);
}

TEST(LrcParser, SortIsStableForEqualTimes) {
    const Document Doc = ParseLrc("[00:05.00]first\n[00:05.00]second\n", 10'000);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    EXPECT_EQ(Doc.Lines[0].Text, "first");
    EXPECT_EQ(Doc.Lines[1].Text, "second");
}

TEST(LrcParser, MetadataTagsAreIgnored) {
    const Document Doc = ParseLrc("[ar:Someone]\n[ti:Song]\n[al:Album]\n[by:me]\n[length: 03:20]\n[re:tool]\n[#:comment]\n[00:01.00]real\n", 0);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_EQ(Doc.Lines[0].Text, "real");
}

TEST(LrcParser, OffsetTagIsFoldedIn) {
    // LRC: a positive offset makes lyrics come earlier.
    const Document Later = ParseLrc("[offset:+500]\n[00:10.00]a\n", 0);
    EXPECT_EQ(Later.Lines[0].StartMs, 9'500);
    const Document Earlier = ParseLrc("[offset:-250]\n[00:10.00]a\n", 0);
    EXPECT_EQ(Earlier.Lines[0].StartMs, 10'250);
    const Document Clamped = ParseLrc("[offset:5000]\n[00:01.00]a\n", 0);
    EXPECT_EQ(Clamped.Lines[0].StartMs, 0) << "times never go negative";
    const Document Huge = ParseLrc("[offset:9999999]\n[00:01.00]a\n", 0);
    EXPECT_EQ(Huge.Lines[0].StartMs, 0);
    const Document Junk = ParseLrc("[offset:abc]\n[00:01.00]a\n", 0);
    EXPECT_EQ(Junk.Lines[0].StartMs, 1'000);
    EXPECT_EQ(Later.OffsetMs, 0) << "the file offset is folded; OffsetMs stays the user's nudge";
}

TEST(LrcParser, EnhancedWordStamps) {
    const Document Doc = ParseLrc("[00:10.00]<00:10.00>Hello <00:10.50>big <00:11.00>world<00:12.00>\n[00:15.00]next\n", 20'000);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    ASSERT_TRUE(Doc.bWordTimed);
    const Line& L = Doc.Lines[0];
    EXPECT_EQ(L.Text, "Hello big world");
    ASSERT_EQ(L.Words.size(), 3u);
    EXPECT_EQ(L.Words[0].Text, "Hello ");
    EXPECT_EQ(L.Words[0].StartMs, 10'000);
    EXPECT_EQ(L.Words[0].EndMs, 10'500);
    EXPECT_EQ(L.Words[2].Text, "world");
    EXPECT_EQ(L.Words[2].EndMs, 12'000);
    EXPECT_EQ(L.EndMs, 12'000) << "a trailing word stamp is the line's sung end";
    std::string Joined;
    for (const Word& W : L.Words) {
        Joined += W.Text;
    }
    EXPECT_EQ(Joined, L.Text) << "words joined are the line text";
    EXPECT_TRUE(Doc.Lines[1].Words.empty());
}

TEST(LrcParser, WordTextBeforeTheFirstStampStartsAtTheLine) {
    const Document Doc = ParseLrc("[00:01.00]So <00:01.40>here\n", 5'000);
    ASSERT_EQ(Doc.Lines[0].Words.size(), 2u);
    EXPECT_EQ(Doc.Lines[0].Words[0].StartMs, 1'000);
    EXPECT_EQ(Doc.Lines[0].Words[0].Text, "So ");
    EXPECT_EQ(Doc.Lines[0].Words[1].EndMs, 5'000);
}

TEST(LrcParser, WordsOnARepeatedLineAreShifted) {
    const Document Doc = ParseLrc("[00:10.00][00:40.00]<00:10.00>la <00:10.50>la\n", 60'000);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    EXPECT_EQ(Doc.Lines[1].Words[0].StartMs, 40'000);
    EXPECT_EQ(Doc.Lines[1].Words[1].StartMs, 40'500);
}

TEST(LrcParser, OutOfOrderWordStampsDropOnlyWordTiming) {
    const Document Doc = ParseLrc("[00:10.00]<00:11.00>b <00:10.50>a\n", 20'000);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_TRUE(Doc.Lines[0].Words.empty());
    EXPECT_EQ(Doc.Lines[0].Text, "b a") << "the stamps are still removed from the text";
    EXPECT_FALSE(Doc.bWordTimed);
}

TEST(LrcParser, AnglesThatAreNotStampsStayText) {
    const Document Doc = ParseLrc("[00:01.00]a <3 b <not a stamp>\n", 0);
    EXPECT_EQ(Doc.Lines[0].Text, "a <3 b <not a stamp>");
    EXPECT_TRUE(Doc.Lines[0].Words.empty());
}

TEST(LrcParser, EmptyTimedLineEndsThePreviousLineAndBreaksTheVerse) {
    const Document Doc = ParseLrc("[00:10.00]sung\n[00:12.00]\n[00:30.00]after\n", 60'000);
    ASSERT_EQ(Doc.Lines.size(), 2u) << "the marker is not a displayed line";
    EXPECT_EQ(Doc.Lines[0].EndMs, 12'000);
    EXPECT_EQ(Doc.Lines[0].Verse, 0);
    EXPECT_EQ(Doc.Lines[1].Verse, 1);
}

TEST(LrcParser, MusicNoteLinesAreInstrumentalMarkers) {
    const Document Doc = ParseLrc("[00:00.00]\xE2\x99\xAA\n[00:18.00]first\n[00:20.00] \xE2\x99\xAB \n[00:40.00]second\n", 60'000);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    EXPECT_EQ(Doc.Lines[0].Text, "first");
    EXPECT_EQ(Doc.Lines[0].EndMs, 20'000);
    EXPECT_EQ(Doc.Lines[1].Verse, 1);
}

TEST(LrcParser, VersesFromBlankLinesAndLongGaps) {
    const Document Doc = ParseLrc("[00:01.00]a\n[00:02.00]b\n\n[00:03.00]c\n[00:04.00]d\n[00:30.00]e\n", 60'000);
    ASSERT_EQ(Doc.Lines.size(), 5u);
    EXPECT_EQ(Doc.Lines[0].Verse, 0);
    EXPECT_EQ(Doc.Lines[1].Verse, 0);
    EXPECT_EQ(Doc.Lines[2].Verse, 1) << "blank source line";
    EXPECT_EQ(Doc.Lines[3].Verse, 1);
    EXPECT_EQ(Doc.Lines[4].Verse, 2) << "26 s after d (held 8 s) is a gap over 4 s";
}

TEST(LrcParser, ShortGapsKeepTheVerse) {
    const Document Doc = ParseLrc("[00:01.00]a\n[00:09.00]b\n[00:12.50]c\n", 60'000);
    EXPECT_EQ(Doc.Lines[2].Verse, 0);
    EXPECT_EQ(Doc.Lines[1].Verse, 0) << "8 s apart: a is held for 8 s, so no gap";
}

TEST(LrcParser, CrLfAndBomAndControlCharacters) {
    const Document Doc = ParseLrc("\xEF\xBB\xBF[00:01.00]a\x01" "b\tc\r\n[00:02.00]d\re\r[00:03.00]f", 0);
    ASSERT_EQ(Doc.Lines.size(), 3u) << "lone CR is a line break too; 'e' is untimed and dropped";
    EXPECT_EQ(Doc.Lines[0].Text, "ab c");
    EXPECT_EQ(Doc.Lines[1].Text, "d");
    EXPECT_EQ(Doc.Lines[2].Text, "f") << "last line without a newline";
}

TEST(LrcParser, InvalidUtf8BecomesReplacementCharacters) {
    const Document Doc = ParseLrc("[00:01.00]ok \xC3\xA9 bad \xFF\xC0\xAF \xED\xA0\x80 end\n", 0);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_EQ(Doc.Lines[0].Text, "ok \xC3\xA9 bad \xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD \xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD end");
}

TEST(LrcParser, NoStampsMeansPlainLyrics) {
    const Document Doc = ParseLrc("[ar:Someone]\nFirst line\nSecond line\n\nThird line\n", 100'000);
    EXPECT_FALSE(Doc.bSynced);
    ASSERT_EQ(Doc.Lines.size(), 3u);
    EXPECT_EQ(Doc.Lines[0].Text, "First line");
    EXPECT_EQ(Doc.Lines[0].StartMs, 0);
    EXPECT_EQ(Doc.Lines[0].EndMs, 0);
    EXPECT_EQ(Doc.Lines[2].Verse, 1);
}

TEST(LrcParser, ParsePlainKeepsBracketsAsText) {
    const Document Doc = ParsePlain("[Chorus]\nLa la\n\n[00:01.00] not a time here\n");
    EXPECT_FALSE(Doc.bSynced);
    ASSERT_EQ(Doc.Lines.size(), 3u);
    EXPECT_EQ(Doc.Lines[0].Text, "[Chorus]");
    EXPECT_EQ(Doc.Lines[2].Text, "[00:01.00] not a time here");
    EXPECT_EQ(Doc.Lines[2].Verse, 1);
}

TEST(LrcParser, UntimedLinesInATimedFileAreDropped) {
    const Document Doc = ParseLrc("Some header text\n[00:01.00]a\nstray\n[00:02.00]b\n", 0);
    ASSERT_EQ(Doc.Lines.size(), 2u);
    EXPECT_TRUE(Doc.bSynced);
}

// --- Hostile input ---

TEST(LrcParser, HugeMinutesAreNotTimesAndCannotOverflow) {
    const Document Doc = ParseLrc("[99999999:99]x\n[9223372036854775807:00.00]y\n[00:01.00]ok\n", 0);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_EQ(Doc.Lines[0].Text, "ok");
    const Document Big = ParseLrc("[99999:59.999]far\n", 0);
    ASSERT_EQ(Big.Lines.size(), 1u);
    EXPECT_EQ(Big.Lines[0].StartMs, Limits::MaxTimeMs) << "clamped to 24 h";
    EXPECT_GE(Big.Lines[0].EndMs, Big.Lines[0].StartMs);
}

TEST(LrcParser, MalformedStampsAreRejected) {
    for (const char* Bad : {"[00:60.00]x", "[:10.00]x", "[00:]x", "[00:1x.00]x", "[00:10.0000]x", "[-1:10.00]x", "[00:10.]x", "[00:10.00", "[ab:cd]x"}) {
        const Document Doc = ParseLrc(Bad, 0);
        EXPECT_FALSE(Doc.bSynced) << Bad;
    }
}

TEST(LrcParser, OversizedInputIsRefused) {
    const std::string Huge(Limits::MaxInputBytes + 1, 'a');
    const Document Doc = ParseLrc(Huge, 0);
    EXPECT_TRUE(Doc.Lines.empty());
    EXPECT_TRUE(ParsePlain(Huge).Lines.empty());
}

TEST(LrcParser, LineAndStampCountsAreCapped) {
    std::string Many;
    for (int I = 0; I < 200; ++I) {
        Many += "[00:01.00]";
    }
    Many += "x\n";
    EXPECT_EQ(ParseLrc(Many, 0).Lines.size(), Limits::MaxTimestampsPerLine);

    std::string Lines;
    for (int I = 0; I < 6'000; ++I) {
        Lines += "[00:01.00]x\n";
    }
    EXPECT_EQ(ParseLrc(Lines, 0).Lines.size(), Limits::MaxLines);
}

TEST(LrcParser, LongLinesAreCutOnACodePointBoundary) {
    std::string Long = "[00:01.00]";
    for (int I = 0; I < 2'000; ++I) {
        Long += "\xC3\xA9"; // two bytes each
    }
    const Document Doc = ParseLrc(Long, 0);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_LE(Doc.Lines[0].Text.size(), Limits::MaxLineBytes);
    EXPECT_EQ(Doc.Lines[0].Text.size() % 2, 0u) << "no half code point at the end";
}

TEST(LrcParser, TooManyWordsKeepsTextWithoutWordTiming) {
    std::string Line = "[00:01.00]";
    for (int I = 0; I < 300; ++I) {
        Line += "<0:01>w"; // the shortest stamp, so the 2 KB line cap still leaves > 256 words
    }
    const Document Doc = ParseLrc(Line, 0);
    ASSERT_EQ(Doc.Lines.size(), 1u);
    EXPECT_TRUE(Doc.Lines[0].Words.empty());
}

TEST(LrcParser, RandomGarbageNeverBreaksInvariants) {
    std::mt19937 Rng(1234);
    const std::string Alphabet = "[]<>:.+-0123456789 \n\r\tabc\xE2\x99\xAA\xFF";
    for (int Round = 0; Round < 300; ++Round) {
        std::string Input;
        const int Length = static_cast<int>(Rng() % 400);
        for (int I = 0; I < Length; ++I) {
            Input += Alphabet[Rng() % Alphabet.size()];
        }
        const Document Doc = ParseLrc(Input, static_cast<std::int64_t>(Rng() % 300'000) - 1'000);
        for (std::size_t I = 0; I < Doc.Lines.size(); ++I) {
            const Line& L = Doc.Lines[I];
            ASSERT_GE(L.StartMs, 0);
            ASSERT_GE(L.EndMs, L.StartMs);
            ASSERT_LE(L.EndMs, Limits::MaxTimeMs + 8'000);
            if (I > 0) {
                ASSERT_GE(L.StartMs, Doc.Lines[I - 1].StartMs);
                ASSERT_GE(L.Verse, Doc.Lines[I - 1].Verse);
            }
            for (const Word& W : L.Words) {
                ASSERT_GE(W.StartMs, L.StartMs);
                ASSERT_LE(W.EndMs, L.EndMs);
                ASSERT_GE(W.EndMs, W.StartMs);
            }
        }
    }
}
