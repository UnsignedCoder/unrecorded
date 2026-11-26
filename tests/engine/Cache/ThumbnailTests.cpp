#include <gtest/gtest.h>

#include <atomic>

#include "engine/Public/Cache/ThumbnailCache.h"
#include "engine/Public/Net/NetworkMonitor.h"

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

TEST(ThumbnailCache, MemoryThenDiskThenNetwork) {
    const auto Dir = std::filesystem::temp_directory_path() / "ytm-thumb-tests";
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

TEST(NetworkMonitor, ProbeAndFailureReportDoNotCrash) {
    // Can't control the machine's connectivity in a unit test; check the plumbing works.
    NetworkMonitor Monitor(std::chrono::milliseconds(50));
    std::atomic<int> Changes{0};
    Monitor.SetChangeCallback([&](bool) { ++Changes; });
    Monitor.ReportNetworkFailure();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(Monitor.IsOnline(), NetworkMonitor::QueryOnline());
}
