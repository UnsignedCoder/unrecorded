#include <gtest/gtest.h>

#include <limits>

#include "engine/Public/Lyrics/LrcParser.h"
#include "engine/Public/Lyrics/Lyrics.h"

using namespace unsignedhx;
using namespace unsignedhx::Lyrics;

namespace {
    /** Lines at 10, 12, 14 s, an instrumental marker at 16 s, then 30 s; track 60 s. */
    Document Sample() {
        return ParseLrc("[00:10.00]a\n[00:12.00]b\n[00:14.00]c\n[00:16.00]\n[00:30.00]d\n", 60'000);
    }
} // namespace

TEST(LyricsLocate, UnsyncedAndEmptyDocumentsHaveNoLine) {
    EXPECT_EQ(Locate(Document{}, 5'000).LineIndex, -1);
    const Document Plain = ParsePlain("one\ntwo\n");
    const Cursor C = Locate(Plain, 5'000);
    EXPECT_EQ(C.LineIndex, -1);
    EXPECT_FALSE(C.bInGap);
}

TEST(LyricsLocate, FindsTheActiveLineByBinarySearch) {
    const Document Doc = Sample();
    EXPECT_EQ(Locate(Doc, 10'000).LineIndex, 0) << "a line starts exactly at its stamp";
    EXPECT_EQ(Locate(Doc, 11'999).LineIndex, 0);
    EXPECT_EQ(Locate(Doc, 12'000).LineIndex, 1);
    EXPECT_EQ(Locate(Doc, 15'000).LineIndex, 2);
    EXPECT_EQ(Locate(Doc, 45'000).LineIndex, 3);
    EXPECT_EQ(Locate(Doc, 600'000).LineIndex, 3) << "past the end stays on the last line";
}

TEST(LyricsLocate, LineProgressFillsAcrossTheLine) {
    const Document Doc = Sample();
    EXPECT_FLOAT_EQ(Locate(Doc, 10'000).LineProgress, 0.0f);
    EXPECT_FLOAT_EQ(Locate(Doc, 11'000).LineProgress, 0.5f);
    EXPECT_FLOAT_EQ(Locate(Doc, 15'000).LineProgress, 0.5f) << "c ends at the marker (16 s)";
    EXPECT_FLOAT_EQ(Locate(Doc, 20'000).LineProgress, 1.0f);
}

TEST(LyricsLocate, BeforeTheFirstLineAndIntroGap) {
    const Document Doc = Sample();
    const Cursor Intro = Locate(Doc, 5'000);
    EXPECT_EQ(Intro.LineIndex, -1);
    EXPECT_TRUE(Intro.bInGap) << "10 s intro is longer than 4 s";
    EXPECT_FLOAT_EQ(Intro.GapProgress, 0.5f);
    const Document Quick = ParseLrc("[00:02.00]a\n", 10'000);
    EXPECT_FALSE(Locate(Quick, 1'000).bInGap) << "a 2 s intro is no gap";
    EXPECT_EQ(Locate(Quick, 1'000).LineIndex, -1);
}

TEST(LyricsLocate, GapAfterAnInstrumentalMarker) {
    const Document Doc = Sample();
    EXPECT_FALSE(Locate(Doc, 15'000).bInGap);
    const Cursor Gap = Locate(Doc, 23'000);
    EXPECT_TRUE(Gap.bInGap) << "16 s to 30 s has no line";
    EXPECT_EQ(Gap.LineIndex, 2) << "the last sung line stays the reference while the dots run";
    EXPECT_FLOAT_EQ(Gap.GapProgress, 0.5f);
    EXPECT_FALSE(Locate(Doc, 30'000).bInGap);
}

TEST(LyricsLocate, LongPastLineWithoutAMarkerIsAGap) {
    // No marker: "a" runs until "b" at 40 s, but a line holds for 8 s at most.
    const Document Doc = ParseLrc("[00:10.00]a\n[00:40.00]b\n", 60'000);
    EXPECT_FALSE(Locate(Doc, 17'000).bInGap);
    const Cursor C = Locate(Doc, 25'000);
    EXPECT_TRUE(C.bInGap);
    EXPECT_FLOAT_EQ(C.GapProgress, (25'000.0f - 18'000.0f) / (40'000.0f - 18'000.0f));
    EXPECT_FLOAT_EQ(C.LineProgress, 1.0f);
}

TEST(LyricsLocate, ShortPausesAreNoGap) {
    const Document Doc = ParseLrc("[00:10.00]a\n[00:11.00]\n[00:14.00]b\n", 60'000);
    EXPECT_FALSE(Locate(Doc, 12'500).bInGap) << "3 s is under the 4 s threshold";
}

TEST(LyricsLocate, NoGapAfterTheLastLine) {
    const Document Doc = ParseLrc("[00:10.00]a\n[00:12.00]\n", 120'000);
    EXPECT_FALSE(Locate(Doc, 100'000).bInGap) << "nothing is coming, so no dots";
}

TEST(LyricsLocate, UserOffsetShiftsTheLyrics) {
    Document Doc = Sample();
    Doc.OffsetMs = 500; // lyrics later
    EXPECT_EQ(Locate(Doc, 10'200).LineIndex, -1);
    EXPECT_EQ(Locate(Doc, 10'500).LineIndex, 0);
    Doc.OffsetMs = -500; // lyrics earlier
    EXPECT_EQ(Locate(Doc, 9'500).LineIndex, 0);
    EXPECT_EQ(Locate(Doc, 11'600).LineIndex, 1);
}

TEST(LyricsLocate, WordProgress) {
    const Document Doc = ParseLrc("[00:10.00]<00:10.00>one <00:11.00>two<00:12.00>\n[00:20.00]x\n", 30'000);
    const Cursor A = Locate(Doc, 10'500);
    EXPECT_EQ(A.WordIndex, 0);
    EXPECT_FLOAT_EQ(A.WordProgress, 0.5f);
    const Cursor B = Locate(Doc, 11'250);
    EXPECT_EQ(B.WordIndex, 1);
    EXPECT_FLOAT_EQ(B.WordProgress, 0.25f);
    const Cursor Done = Locate(Doc, 13'000);
    EXPECT_EQ(Done.WordIndex, 1);
    EXPECT_FLOAT_EQ(Done.WordProgress, 1.0f);
    EXPECT_EQ(Locate(Doc, 20'500).WordIndex, -1) << "a line without word timing";
}

TEST(LyricsLocate, LineStartedBeforeItsFirstWord) {
    const Document Doc = ParseLrc("[00:10.00]<00:10.60>late <00:11.00>word\n", 20'000);
    const Cursor C = Locate(Doc, 10'300);
    EXPECT_EQ(C.LineIndex, 0);
    EXPECT_EQ(C.WordIndex, 0);
    EXPECT_FLOAT_EQ(C.WordProgress, 0.0f);
}

TEST(LyricsLocate, ExtremePositionsAndCorruptDocumentsAreSafe) {
    const Document Doc = Sample();
    constexpr std::int64_t Max = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t Min = std::numeric_limits<std::int64_t>::min();
    EXPECT_EQ(Locate(Doc, Max).LineIndex, 3);
    EXPECT_EQ(Locate(Doc, Min).LineIndex, -1);
    EXPECT_EQ(Locate(Doc, -1).LineIndex, -1);

    Document Corrupt;
    Corrupt.bSynced = true;
    Corrupt.OffsetMs = Min;
    Corrupt.Lines.push_back(Line{.StartMs = Min, .EndMs = Max, .Text = "x", .Words = {Word{.StartMs = Max, .EndMs = Min, .Text = "w"}}});
    Corrupt.Lines.push_back(Line{.StartMs = Max, .EndMs = Min, .Text = "y"});
    for (const std::int64_t P : {Min, std::int64_t{-1}, std::int64_t{0}, std::int64_t{1}, Max}) {
        const Cursor C = Locate(Corrupt, P);
        EXPECT_GE(C.LineProgress, 0.0f);
        EXPECT_LE(C.LineProgress, 1.0f);
        EXPECT_GE(C.WordProgress, 0.0f);
        EXPECT_LE(C.WordProgress, 1.0f);
        EXPECT_GE(C.GapProgress, 0.0f);
        EXPECT_LE(C.GapProgress, 1.0f);
    }
}

TEST(LyricsLocate, SweepIsMonotonic) {
    const Document Doc = ParseLrc("[00:01.00]a\n[00:03.00]b\n[00:03.00]c\n[00:09.00]d\n[00:30.00]e\n", 40'000);
    int Last = -1;
    for (std::int64_t P = 0; P <= 40'000; P += 37) {
        const Cursor C = Locate(Doc, P);
        ASSERT_GE(C.LineIndex, Last);
        Last = C.LineIndex;
    }
    EXPECT_EQ(Last, 4);
}
