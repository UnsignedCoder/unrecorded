#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "engine/Public/Core/ListDiff.h"

using namespace unsignedhx;

namespace {
    using Keys = std::vector<std::string>;

    ListDiff::Plan PlanOf(const Keys& Old, const Keys& New, const std::size_t MaxOps = std::numeric_limits<std::size_t>::max()) {
        return ListDiff::Compute<std::string>(std::span<const std::string>(Old), std::span<const std::string>(New), MaxOps);
    }

    /** Applies the plan and checks it lands exactly on New. */
    void ExpectLandsOn(const Keys& Old, const Keys& New, const ListDiff::Plan& Plan) {
        ASSERT_FALSE(Plan.bTooMany);
        Keys Rows = Old;
        ListDiff::Apply<std::string>(Rows, Plan, std::span<const std::string>(New));
        EXPECT_EQ(Rows, New);
        ASSERT_EQ(Plan.OldIndexOf.size(), New.size());
        for (std::size_t I = 0; I < New.size(); ++I) {
            if (Plan.OldIndexOf[I] >= 0) {
                EXPECT_EQ(Old[static_cast<std::size_t>(Plan.OldIndexOf[I])], New[I]);
            }
        }
    }

    Keys Range(const int Count, const char* Prefix = "k") {
        Keys Out;
        for (int I = 0; I < Count; ++I) {
            Out.push_back(Prefix + std::to_string(I));
        }
        return Out;
    }
} // namespace

TEST(ListDiff, SameListIsNoWork) {
    const Keys A = {"a", "b", "c"};
    const ListDiff::Plan Plan = PlanOf(A, A);
    EXPECT_TRUE(Plan.IsIdentity());
    EXPECT_EQ(Plan.OldIndexOf, (std::vector<int>{0, 1, 2}));
}

TEST(ListDiff, InsertsLandAsRuns) {
    const Keys Old = {"a", "d"};
    const Keys New = {"a", "b", "c", "d", "e"};
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Inserted, 3);
    EXPECT_EQ(Plan.Moved, 0);
    ASSERT_EQ(Plan.Ops.size(), 2u); // "e" at the end, then "b c" as one run
    EXPECT_EQ(Plan.Ops[1].Type, ListDiff::Op::Kind::Insert);
    EXPECT_EQ(Plan.Ops[1].Count, 2);
    EXPECT_EQ(Plan.Ops[1].At, 1);
}

TEST(ListDiff, RemovalsAreBackToFrontRuns) {
    const Keys Old = {"a", "b", "c", "d", "e", "f"};
    const Keys New = {"a", "d", "f"};
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Removed, 3);
    ASSERT_EQ(Plan.Ops.size(), 2u);
    EXPECT_EQ(Plan.Ops[0].At, 4); // "e" first, so "b c" keeps its indices
    EXPECT_EQ(Plan.Ops[1].At, 1);
    EXPECT_EQ(Plan.Ops[1].Count, 2);
}

TEST(ListDiff, OneRowFromTopToBottomIsOneMove) {
    const Keys Old = Range(50);
    Keys New = Old;
    std::rotate(New.begin(), New.begin() + 1, New.end());
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Moved, 1);
    ASSERT_EQ(Plan.Ops.size(), 1u);
    EXPECT_EQ(Plan.Ops[0].At, 0);
    EXPECT_EQ(Plan.Ops[0].To, 49);
}

TEST(ListDiff, OneRowFromBottomToTopIsOneMove) {
    const Keys Old = Range(50);
    Keys New = Old;
    std::rotate(New.rbegin(), New.rbegin() + 1, New.rend());
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Moved, 1);
}

TEST(ListDiff, SwapIsOneMove) {
    const Keys Old = {"a", "b", "c", "d"};
    const Keys New = {"a", "c", "b", "d"};
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Moved, 1);
}

TEST(ListDiff, DuplicatesMatchInOrderAndMoveIndependently) {
    // The same video twice in a playlist: the second copy is removed, the first stays.
    const Keys Old = {"x", "a", "x", "b"};
    const Keys New = {"x", "a", "b"};
    ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Removed, 1);
    EXPECT_EQ(Plan.Ops[0].At, 2);
    EXPECT_EQ(Plan.OldIndexOf[0], 0);

    // A third copy appears and one moves to the end.
    const Keys Later = {"a", "x", "b", "x", "x"};
    Plan = PlanOf(Old, Later);
    ExpectLandsOn(Old, Later, Plan);
    EXPECT_EQ(Plan.Inserted, 1);
    EXPECT_EQ(Plan.Removed, 0);
}

TEST(ListDiff, EmptyToFullAndFullToEmpty) {
    const Keys Full = Range(20);
    ListDiff::Plan Plan = PlanOf({}, Full);
    ExpectLandsOn({}, Full, Plan);
    ASSERT_EQ(Plan.Ops.size(), 1u);
    EXPECT_EQ(Plan.Ops[0].Type, ListDiff::Op::Kind::Insert);
    EXPECT_EQ(Plan.Ops[0].Count, 20);

    Plan = PlanOf(Full, {});
    ExpectLandsOn(Full, {}, Plan);
    ASSERT_EQ(Plan.Ops.size(), 1u);
    EXPECT_EQ(Plan.Ops[0].Type, ListDiff::Op::Kind::Remove);
    EXPECT_EQ(Plan.Ops[0].Count, 20);

    EXPECT_TRUE(PlanOf({}, {}).IsIdentity());
}

TEST(ListDiff, MixedEditsLandExactly) {
    const Keys Old = {"a", "b", "c", "d", "e", "f", "g"};
    const Keys New = {"g", "b", "new1", "d", "a", "new2", "f"};
    const ListDiff::Plan Plan = PlanOf(Old, New);
    ExpectLandsOn(Old, New, Plan);
    EXPECT_EQ(Plan.Removed, 2); // c, e
    EXPECT_EQ(Plan.Inserted, 2);
}

TEST(ListDiff, RandomEditsAlwaysLandExactly) {
    std::mt19937 Random(1234);
    for (int Round = 0; Round < 400; ++Round) {
        const int Size = std::uniform_int_distribution<int>(0, 40)(Random);
        Keys Old;
        for (int I = 0; I < Size; ++I) {
            Old.push_back("k" + std::to_string(std::uniform_int_distribution<int>(0, 25)(Random))); // duplicates on purpose
        }
        Keys New = Old;
        const int Edits = std::uniform_int_distribution<int>(0, 8)(Random);
        for (int E = 0; E < Edits; ++E) {
            const int What = std::uniform_int_distribution<int>(0, 2)(Random);
            if (What == 0 || New.empty()) {
                const int At = std::uniform_int_distribution<int>(0, static_cast<int>(New.size()))(Random);
                New.insert(New.begin() + At, "k" + std::to_string(std::uniform_int_distribution<int>(0, 40)(Random)));
            } else if (What == 1) {
                New.erase(New.begin() + std::uniform_int_distribution<int>(0, static_cast<int>(New.size()) - 1)(Random));
            } else {
                const int From = std::uniform_int_distribution<int>(0, static_cast<int>(New.size()) - 1)(Random);
                const int To = std::uniform_int_distribution<int>(0, static_cast<int>(New.size()) - 1)(Random);
                std::string Moving = New[static_cast<std::size_t>(From)];
                New.erase(New.begin() + From);
                New.insert(New.begin() + To, std::move(Moving));
            }
        }
        if (Round % 50 == 0) {
            std::shuffle(New.begin(), New.end(), Random);
        }
        ExpectLandsOn(Old, New, PlanOf(Old, New));
    }
}

TEST(ListDiff, TooManyStepsStopsEarly) {
    Keys Old = Range(200);
    Keys New = Old;
    std::mt19937 Random(7);
    std::shuffle(New.begin(), New.end(), Random);
    const ListDiff::Plan Plan = PlanOf(Old, New, 16);
    EXPECT_TRUE(Plan.bTooMany);
    EXPECT_LE(Plan.Ops.size(), 16u);
}

TEST(ListDiff, FiveThousandRowsWithEditsTakeAFewMilliseconds) {
    const Keys Old = Range(5000);
    Keys New = Old;
    New.erase(New.begin() + 100, New.begin() + 110);     // a run removed
    New.insert(New.begin() + 2500, {"n1", "n2", "n3"});  // a run added
    std::rotate(New.begin() + 10, New.begin() + 11, New.begin() + 4000); // one row moved far
    std::swap(New[4500], New[4600]);
    (void)PlanOf(Old, New, 256); // warm up (first-touch page faults are not the diff's cost)
    const auto Start = std::chrono::steady_clock::now();
    const ListDiff::Plan Plan = PlanOf(Old, New, 256);
    const double Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Start).count();
    ExpectLandsOn(Old, New, Plan);
    EXPECT_LE(Plan.Moved, 3);
    std::printf("[ ListDiff ] 5000 rows, %zu steps: %.2f ms\n", Plan.Ops.size(), Ms);
    EXPECT_LT(Ms, 50.0) << "debug build budget; release is well under 5 ms";

    // A full shuffle gives up quickly instead of planning 5000 moves.
    Keys Shuffled = Old;
    std::mt19937 Random(3);
    std::shuffle(Shuffled.begin(), Shuffled.end(), Random);
    const auto ShuffleStart = std::chrono::steady_clock::now();
    const ListDiff::Plan Gave = PlanOf(Old, Shuffled, 256);
    const double ShuffleMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ShuffleStart).count();
    EXPECT_TRUE(Gave.bTooMany);
    std::printf("[ ListDiff ] 5000 rows shuffled, gave up after %zu steps: %.2f ms\n", Gave.Ops.size(), ShuffleMs);
    EXPECT_LT(ShuffleMs, 50.0);
}
