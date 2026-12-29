#include <gtest/gtest.h>

#include <atomic>
#include <fstream>

#include "engine/Public/Cache/ThumbnailCache.h"
#include "engine/Public/Net/NetworkMonitor.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

TEST(ThumbnailCache, HostAllowlistBlocksEverythingButGoogleImageCdns) {
    EXPECT_TRUE(ThumbnailCache::IsAllowedHost("https://lh3.googleusercontent.com/abc=w120-h120"));
    EXPECT_TRUE(ThumbnailCache::IsAllowedHost("https://i.ytimg.com/vi/x/hqdefault.jpg"));
    EXPECT_TRUE(ThumbnailCache::IsAllowedHost("https://yt3.ggpht.com/abc"));
    EXPECT_FALSE(ThumbnailCache::IsAllowedHost("http://lh3.googleusercontent.com/abc")) << "https only";
    EXPECT_FALSE(ThumbnailCache::IsAllowedHost("https://evil.example/x.png"));
    EXPECT_FALSE(ThumbnailCache::IsAllowedHost("https://googleusercontent.com.evil.example/x"));
    EXPECT_FALSE(ThumbnailCache::IsAllowedHost("https://lh3.googleusercontent.com@evil.example/x"));
    EXPECT_FALSE(ThumbnailCache::IsAllowedHost("file:///C:/Windows/win.ini"));
}

TEST(ThumbnailCache, SizeRewrite) {
    EXPECT_EQ(ThumbnailCache::SizedUrl("https://lh3.googleusercontent.com/abc=w60-h60-l90-rj", 544),
              "https://lh3.googleusercontent.com/abc=w544-h544-l90-rj");
    EXPECT_EQ(ThumbnailCache::SizedUrl("https://lh3.googleusercontent.com/abc=s120", 226), "https://lh3.googleusercontent.com/abc=w226-h226");
    EXPECT_EQ(ThumbnailCache::SizedUrl("https://i.ytimg.com/vi/x/hqdefault.jpg", 544), "https://i.ytimg.com/vi/x/hqdefault.jpg");
}

// ADR-0238: the rewrite was a std::regex over a URL from a remote response (recursive
// backtracking: a long suffix exhausted the stack or threw error_complexity). Same results, linear.
TEST(ThumbnailCache, SizeRewriteMatchesTheOldPatternAndIsLinear) {
    const std::string Base = "https://yt3.ggpht.com/a";
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=s176-c-k-c0x00ffffff-no-rj", 60), Base + "=w60-h60-c-k-c0x00ffffff-no-rj");
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=w1-h2", 60), Base + "=w60-h60");
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=w12h3", 60), Base + "=w12h3=w60-h60") << "not a size suffix: appended";
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=s-1", 60), Base + "=s-1=w60-h60");
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=s1A", 60), Base + "=s1A=w60-h60") << "upper case is outside the suffix set";
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=x=s5", 60), Base + "=x=w60-h60") << "the last '=' decides";
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base, 60), Base + "=w60-h60");
    EXPECT_EQ(ThumbnailCache::SizedUrl(Base + "=s5", 0), Base + "=s5") << "no size: unchanged";

    // The input that crashed the regex engine (libstdc++ at 10,000; MSVC throws error_complexity), and far longer.
    const std::string Hostile = Base + "=s1" + std::string(1'000'000, 'a') + "!";
    std::string Sized;
    ASSERT_NO_THROW(Sized = ThumbnailCache::SizedUrl(Hostile, 60));
    EXPECT_EQ(Sized, Hostile + "=w60-h60");
    const std::string LongSuffix = Base + "=s1" + std::string(1'000'000, 'a');
    EXPECT_EQ(ThumbnailCache::SizedUrl(LongSuffix, 60), Base + "=w60-h60" + std::string(1'000'000, 'a'));
}

TEST(ThumbnailCache, MemoryThenDiskThenNetwork) {
    const auto Dir = Testing::TestTempDir("ytm-thumb-tests");
    std::filesystem::remove_all(Dir);
    std::atomic<int> NetworkCalls{0};
    auto Fetch = [&](const std::string& Url, const std::stop_token&) -> Result<std::string> {
        ++NetworkCalls;
        return std::string("PNGDATA:") + Url;
    };
    const std::string Url = "https://lh3.googleusercontent.com/art=w60-h60";
    {
        ThumbnailCache Cache(Dir, Fetch);
        auto A = Cache.Get(Url, 226);
        ASSERT_TRUE(A);
        EXPECT_EQ(*A, "PNGDATA:https://lh3.googleusercontent.com/art=w226-h226");
        EXPECT_TRUE(Cache.Get(Url, 226)) << "memory hit";
        EXPECT_EQ(NetworkCalls.load(), 1);
        EXPECT_FALSE(Cache.Get("https://evil.example/x.png", 100));
        EXPECT_EQ(NetworkCalls.load(), 1) << "blocked hosts never reach the network";
    }
    ThumbnailCache Fresh(Dir, Fetch); // new process: memory empty, disk warm
    ASSERT_TRUE(Fresh.Get(Url, 226));
    EXPECT_EQ(NetworkCalls.load(), 1) << "disk hit";
    ASSERT_TRUE(Fresh.Get(Url, 544));
    EXPECT_EQ(NetworkCalls.load(), 2) << "different size is a different image";
}

TEST(ThumbnailCache, StartupSweepsTempsAndDiskStaysUnderTheCap) {
    const auto Dir = Testing::TestTempDir("ytm-thumb-trim-tests");
    std::filesystem::remove_all(Dir);
    std::filesystem::create_directories(Dir);
    for (const char* Name : {"a.img", "b.img", "c.img"}) {
        std::ofstream(Dir / Name, std::ios::binary) << std::string(1000, 'x');
    }
    std::ofstream(Dir / "d.img.tmp", std::ios::binary) << "crash leftover";
    auto Fetch = [](const std::string&, const std::stop_token&) -> Result<std::string> { return std::string(2000, 'y'); };

    ThumbnailCache Cache(Dir, Fetch, 2500);
    EXPECT_FALSE(std::filesystem::exists(Dir / "d.img.tmp"));
    EXPECT_LE(Cache.GetDiskBytes(), 2500u) << "trimmed at startup";

    ASSERT_TRUE(Cache.Get("https://lh3.googleusercontent.com/new=w60-h60", 226));
    std::uint64_t OnDisk = 0;
    for (const auto& Item : std::filesystem::directory_iterator(Dir)) { OnDisk += Item.file_size(); }
    EXPECT_LE(OnDisk, 2500u) << "trimmed after the insert";
    EXPECT_EQ(Cache.GetDiskBytes(), OnDisk);
}

TEST(NetworkMonitor, ProbeAndFailureReportDoNotCrash) {
    // Can't control the machine's connectivity in a unit test; check the plumbing works.
    NetworkMonitor Monitor(std::chrono::milliseconds(50));
    std::atomic<int> Changes{0};
    Monitor.SetChangeCallback([&](bool) { ++Changes; });
    Monitor.ReportNetworkFailure();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(Monitor.IsOnline(), NetworkMonitor::QueryOnline());
}
