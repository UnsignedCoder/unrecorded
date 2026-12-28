#include <gtest/gtest.h>

#include <compare>
#include <filesystem>
#include <fstream>
#include <string>

#include "engine/Public/Core/Paths.h"
#include "engine/Public/Update/UpdateChecker.h"

using namespace unsignedhx;

// Update check (9.10.3): parsing, semver, the daily limit and request shape. No network: a fake
// transport answers with fixtures.

namespace {
    std::string ReadFixture(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/synthetic/" + Name, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    /** A transport that records the request and answers with a fixed response. */
    struct FakeGitHub {
        long Status = 200;
        std::string Body;
        int Calls = 0;
        HttpRequest Last;
        UpdateChecker::SendFn Fn() {
            return [this](const HttpRequest& Request, const std::stop_token&) -> Result<HttpResponse> {
                ++Calls;
                Last = Request;
                return HttpResponse{.Status = Status, .Headers = {}, .Body = Body};
            };
        }
    };

    std::chrono::system_clock::time_point At(std::int64_t Seconds) { return std::chrono::system_clock::time_point(std::chrono::seconds(Seconds)); }
} // namespace

TEST(SemVer, ParsesStrictly) {
    ASSERT_TRUE(SemVer::Parse("1.2.3"));
    EXPECT_EQ(SemVer::Parse("v1.2.3")->ToString(), "1.2.3");
    EXPECT_EQ(SemVer::Parse("1.2.3-rc.1+build.7")->ToString(), "1.2.3-rc.1");
    for (const char* Bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.02.3", "1.2.3-", "1.2.3-01", "1.2.3+", "1..3", " 1.2.3", "1.2.3 ", "1.2.x",
                            "v1.2.3/../x", "1.2.3-r c", "99999999999.0.0", "1.2.3-\xC3\xA9"}) {
        EXPECT_FALSE(SemVer::Parse(Bad)) << "accepted: " << Bad;
    }
}

TEST(SemVer, OrdersBySemverPrecedence) {
    // The ordering example from semver.org section 11, plus build metadata being ignored.
    const char* Ordered[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.1.0", "2.0.0"};
    for (std::size_t I = 1; I < std::size(Ordered); ++I) {
        EXPECT_LT(*SemVer::Parse(Ordered[I - 1]), *SemVer::Parse(Ordered[I])) << Ordered[I - 1] << " < " << Ordered[I];
    }
    EXPECT_EQ(*SemVer::Parse("1.0.0+a"), *SemVer::Parse("1.0.0+b"));
    EXPECT_TRUE(UpdateChecker::IsNewer("1.2.0", "1.1.9"));
    EXPECT_FALSE(UpdateChecker::IsNewer("1.2.0", "1.2.0"));
    EXPECT_FALSE(UpdateChecker::IsNewer("1.1.0", "1.2.0")) << "never offers a downgrade";
    EXPECT_FALSE(UpdateChecker::IsNewer("garbage", "1.0.0"));
}

// Review batch 4: two numeric pre-release identifiers were compared through *ParseNumber, which
// is empty for a number Parse would refuse (2^31 and up); a SemVer built directly could hold one,
// and the dereference was undefined behaviour.
TEST(SemVer, HugeNumericPreReleaseIdentifiersCompareWithoutParsing) {
    const SemVer Huge{1, 0, 0, "rc.99999999999999999999"};
    const SemVer Small{1, 0, 0, "rc.2"};
    EXPECT_GT(Huge, Small);
    EXPECT_LT(Small, Huge);
    EXPECT_EQ(Huge, (SemVer{1, 0, 0, "rc.99999999999999999999"}));
    EXPECT_LT((SemVer{1, 0, 0, "rc.99999999999999999998"}), Huge);
    EXPECT_EQ((SemVer{1, 0, 0, "rc.10"} <=> SemVer{1, 0, 0, "rc.9"}), std::strong_ordering::greater) << "numeric, not text";
}

TEST(UpdateChecker, ParsesARealShapedReleaseAndIgnoresItsUrls) {
    const Result<UpdateInfo> Info = UpdateChecker::ParseLatestRelease(ReadFixture("github_release_latest.json"));
    ASSERT_TRUE(Info) << Info.error().ToString();
    EXPECT_EQ(Info->Version, "1.2.0");
    EXPECT_EQ(Info->Tag, "v1.2.0");
    // The fixture's html_url and asset URLs point at evil.example: the page is rebuilt from the tag.
    EXPECT_EQ(Info->PageUrl, "https://github.com/UnsignedCoder/unrecorded/releases/tag/v1.2.0");
}

TEST(UpdateChecker, RefusesDraftsPrereleasesAndOddTags) {
    for (const char* Body : {R"({"tag_name":"v2.0.0","draft":true})", R"({"tag_name":"v2.0.0","prerelease":true})", R"({"tag_name":"2.0.0"})",
                             R"({"tag_name":"v2.0.0/../../../evil"})", R"({"tag_name":"v2.0.0?x=1"})", R"({"tag_name":"v2.0.0#frag"})", R"({"tag_name":"v2.0"})",
                             R"({"tag_name":7})", R"({})", R"([])", "not json", R"({"tag_name":"v1.0.0%2F..%2F"})"}) {
        EXPECT_FALSE(UpdateChecker::ParseLatestRelease(Body)) << "accepted: " << Body;
    }
    // Over-deep JSON is refused before nlohmann walks it.
    EXPECT_FALSE(UpdateChecker::ParseLatestRelease(std::string(100, '[') + std::string(100, ']')));
    // A build-metadata '+' is encoded in the page URL.
    const Result<UpdateInfo> Plus = UpdateChecker::ParseLatestRelease(R"({"tag_name":"v2.0.0+win"})");
    ASSERT_TRUE(Plus);
    EXPECT_EQ(Plus->PageUrl, "https://github.com/UnsignedCoder/unrecorded/releases/tag/v2.0.0%2Bwin");
}

TEST(UpdateChecker, SendsOnePinnedNoRedirectRequestWithACap) {
    FakeGitHub GitHub{.Body = ReadFixture("github_release_latest.json")};
    UpdateChecker Checker(GitHub.Fn(), {}, "1.1.0");
    const Result<UpdateCheckResult> R = Checker.Check(true, At(1'800'000'000));
    ASSERT_TRUE(R) << R.error().ToString();
    ASSERT_TRUE(R->Update);
    EXPECT_EQ(R->Update->Version, "1.2.0");
    EXPECT_EQ(GitHub.Calls, 1);
    EXPECT_EQ(GitHub.Last.Url, "https://api.github.com/repos/UnsignedCoder/unrecorded/releases/latest");
    EXPECT_EQ(GitHub.Last.Method, HttpMethod::Get);
    EXPECT_FALSE(GitHub.Last.bFollowRedirects);
    EXPECT_EQ(GitHub.Last.MaxRetries, 0);
    EXPECT_LE(GitHub.Last.MaxResponseBytes, 256u * 1024u);
    EXPECT_EQ(GitHub.Last.Headers.at("User-Agent"), "Unrecorded/1.1.0");
    EXPECT_FALSE(GitHub.Last.Headers.contains("Authorization")) << "no token, no cookies";
    EXPECT_FALSE(GitHub.Last.Headers.contains("Cookie"));
}

TEST(UpdateChecker, NoUpdateWhenCurrentOrNoReleaseOrError) {
    FakeGitHub Same{.Body = ReadFixture("github_release_latest.json")};
    UpdateChecker Current(Same.Fn(), {}, "1.2.0");
    ASSERT_TRUE(Current.Check(true, At(1'800'000'000)));
    EXPECT_FALSE(Current.Check(true, At(1'800'000'000))->Update);

    FakeGitHub None{.Status = 404, .Body = R"({"message":"Not Found"})"};
    UpdateChecker Empty(None.Fn(), {}, "1.0.0");
    const Result<UpdateCheckResult> R = Empty.Check(true, At(1'800'000'000));
    ASSERT_TRUE(R);
    EXPECT_FALSE(R->Update);

    FakeGitHub Limited{.Status = 403, .Body = R"({"message":"API rate limit exceeded"})"};
    UpdateChecker RateLimited(Limited.Fn(), {}, "1.0.0");
    EXPECT_FALSE(RateLimited.Check(true, At(1'800'000'000))) << "a non-200 is an error, never a release";

    FakeGitHub Redirect{.Status = 302, .Body = ""};
    UpdateChecker Redirected(Redirect.Fn(), {}, "1.0.0");
    EXPECT_FALSE(Redirected.Check(true, At(1'800'000'000))) << "redirects are not followed";
}

TEST(UpdateChecker, ScheduledChecksRunAtMostOnceADayAndPersist) {
    ASSERT_TRUE(Paths::Initialise());
    const auto State = Paths::GetLocalDir() / "update-tests" / "update_check.json";
    std::filesystem::create_directories(State.parent_path());
    std::filesystem::remove(State);
    FakeGitHub GitHub{.Body = ReadFixture("github_release_latest.json")};
    const std::int64_t T0 = 1'800'000'000;
    {
        UpdateChecker Checker(GitHub.Fn(), State, "1.0.0");
        ASSERT_TRUE(Checker.Check(false, At(T0)));
        EXPECT_EQ(GitHub.Calls, 1);
        const Result<UpdateCheckResult> Again = Checker.Check(false, At(T0 + 3600));
        ASSERT_TRUE(Again);
        EXPECT_TRUE(Again->bSkippedRecentlyChecked);
        EXPECT_EQ(GitHub.Calls, 1);
        ASSERT_TRUE(Checker.Check(true, At(T0 + 3600))) << "Check now ignores the limit";
        EXPECT_EQ(GitHub.Calls, 2);
    }
    // A new process reads the time back from the file.
    UpdateChecker Restarted(GitHub.Fn(), State, "1.0.0");
    EXPECT_TRUE(Restarted.Check(false, At(T0 + 7200))->bSkippedRecentlyChecked);
    ASSERT_TRUE(Restarted.Check(false, At(T0 + 3600 + 24 * 3600 + 1)));
    EXPECT_EQ(GitHub.Calls, 3);
    // A clock set back (last check "in the future") counts as due.
    ASSERT_TRUE(Restarted.Check(false, At(T0 - 100'000)));
    EXPECT_EQ(GitHub.Calls, 4);
    // A corrupt state file is ignored, not fatal.
    std::ofstream(State, std::ios::binary) << "{not json";
    ASSERT_TRUE(UpdateChecker(GitHub.Fn(), State, "1.0.0").Check(false, At(T0)));
    EXPECT_EQ(GitHub.Calls, 5);
}
