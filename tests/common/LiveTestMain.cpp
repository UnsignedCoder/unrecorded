// main() for ytm_engine_tests: LIVE_* tests run only when YTM_TESTS_USE_REAL_PROFILE=1.
//
// ctest's "live" label keeps them out of a normal run, but two slips reached YouTube anyway
// (2027-01-01): a hand-written --gtest_filter such as `EngineApi*` that matched
// EngineApi.LIVE_..., and `ctest --rerun-failed`, which ignored -LE when no failed-test list
// existed. This closes both: unless the live flag is set (the win-debug-live preset sets it), every
// LIVE_* test is removed from the filter, whatever the command line says. Listing
// (--gtest_list_tests, which gtest_discover_tests uses) is left alone, so the "live" ctest entries
// are still discovered; run without the flag, they run zero tests and say why.
#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
    bool LiveAllowed() {
        const char* Flag = std::getenv("YTM_TESTS_USE_REAL_PROFILE");
        return Flag && Flag[0] == '1';
    }

    /** Adds *LIVE_* to the negative part of a gtest filter ("POS[-NEG]"). */
    std::string WithoutLiveTests(const std::string& Filter) {
        const std::string Positive = Filter.empty() ? std::string("*") : Filter;
        return Positive.find('-') == std::string::npos ? Positive + "-*LIVE_*" : Positive + ":*LIVE_*";
    }
} // namespace

int main(int Argc, char** Argv) {
    testing::InitGoogleTest(&Argc, Argv);
    if (!LiveAllowed() && !GTEST_FLAG_GET(list_tests)) {
        const std::string Filter = GTEST_FLAG_GET(filter);
        GTEST_FLAG_SET(filter, WithoutLiveTests(Filter));
        if (Filter.find("LIVE_") != std::string::npos) {
            std::fputs("LiveTestMain: LIVE_ tests are skipped; set YTM_TESTS_USE_REAL_PROFILE=1 (win-debug-live preset) to run them\n", stderr);
        }
    }
    return RUN_ALL_TESTS();
}
