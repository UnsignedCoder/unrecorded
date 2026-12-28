#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "engine/Public/Cache/ArtworkIdentity.h"
#include "engine/Public/Cache/ThumbnailCache.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// ADR-0213: the ytimg rule (ADR-0188) for every thumbnail host, and keeping the URL already
// shown or stored, so an identical refresh changes nothing on screen, in memory or on disk.

TEST(ArtworkIdentity, YtimgIgnoresOnlyTheSignature) {
    const std::string A = "https://i.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=CJulotgG-1&rs=AMzJL3a";
    EXPECT_TRUE(ArtworkIdentity::Same(A, A));
    EXPECT_TRUE(ArtworkIdentity::Same(A, "https://i.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=CKuxotgG-2&rs=AMzJL3b"));
    EXPECT_FALSE(ArtworkIdentity::Same(A, "https://i.ytimg.com/pl_c/PLy/studio_square_thumbnail.jpg?sqp=CJulotgG-1&rs=AMzJL3a")) << "another playlist";
    EXPECT_FALSE(ArtworkIdentity::Same(A, "https://i9.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=x")) << "another host";
    EXPECT_FALSE(ArtworkIdentity::Same(A, "http://i.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=x")) << "another scheme";
    EXPECT_TRUE(ArtworkIdentity::IsSigned(A));
    EXPECT_FALSE(ArtworkIdentity::IsSigned("https://lh3.googleusercontent.com/a=w226-h226"));
}

TEST(ArtworkIdentity, GoogleImageHostsIgnoreOnlyTheSize) {
    // The size is rewritten per request by ThumbnailCache::SizedUrl anyway.
    EXPECT_TRUE(ArtworkIdentity::Same("https://lh3.googleusercontent.com/abc=w60-h60-l90-rj", "https://lh3.googleusercontent.com/abc=w544-h544-l90-rj"));
    EXPECT_TRUE(ArtworkIdentity::Same("https://yt3.ggpht.com/xyz=s88-c-k-c0x00ffffff-no-rj", "https://yt3.ggpht.com/xyz=s176-c-k-c0x00ffffff-no-rj"));
    EXPECT_TRUE(ArtworkIdentity::Same("https://yt3.googleusercontent.com/xyz=w544-h544-p-l90-rj", "https://yt3.googleusercontent.com/xyz=w1200-h1200-p-l90-rj"));
    EXPECT_TRUE(ArtworkIdentity::Same("https://lh3.googleusercontent.com/abc=w226-h226?x=1", "https://lh3.googleusercontent.com/abc=w226-h226")) << "the query is not the picture there";
    EXPECT_FALSE(ArtworkIdentity::Same("https://lh3.googleusercontent.com/a=w226", "https://lh3.googleusercontent.com/b=w226")) << "another picture";
    EXPECT_FALSE(ArtworkIdentity::Same("https://lh3.googleusercontent.com/abc=w60-h60-p", "https://lh3.googleusercontent.com/abc=w60-h60-c")) << "another crop";
    EXPECT_FALSE(ArtworkIdentity::Same("https://yt3.ggpht.com/xyz=s88", "https://yt3.googleusercontent.com/xyz=s88")) << "another host";
}

TEST(ArtworkIdentity, ElsewhereOnlyEqualStringsAreTheSame) {
    EXPECT_FALSE(ArtworkIdentity::Same("https://music.youtube.com/image/mixart?r=AAA", "https://music.youtube.com/image/mixart?r=BBB")) << "the query is the picture";
    EXPECT_FALSE(ArtworkIdentity::Same("https://evil.example/ytimg.com/x.jpg?a", "https://evil.example/ytimg.com/x.jpg?b"));
    EXPECT_FALSE(ArtworkIdentity::Same("https://i.ytimg.com@evil.example/x.jpg?a", "https://i.ytimg.com@evil.example/x.jpg?b")) << "userinfo tricks";
    EXPECT_FALSE(ArtworkIdentity::Same("https://evilytimg.com/x.jpg?a", "https://evilytimg.com/x.jpg?b")) << "not a subdomain";
    EXPECT_FALSE(ArtworkIdentity::Same("https://i.ytimg.com?a", "https://i.ytimg.com?b")) << "no path";
    EXPECT_FALSE(ArtworkIdentity::Same("not a url", "not a url either"));
}

TEST(ArtworkIdentity, KeepsTheStoredUrlsOfAnIdenticalRefresh) {
    const auto Signed = [](const std::string& Id, const std::string& Sig) { return "https://i.ytimg.com/pl_c/" + Id + "/studio_square_thumbnail.jpg?sqp=" + Sig; };
    ShelfPage Shown;
    Shown.Shelves.push_back(Shelf{.Title = "Mixed for you",
                                  .Cards = {Card{.Kind = ItemKind::Playlist, .Title = "A", .BrowseId = "VLPLa", .ThumbnailUrl = Signed("PLa", "old")},
                                            Card{.Kind = ItemKind::Playlist, .Title = "B", .BrowseId = "VLPLb", .ThumbnailUrl = Signed("PLb", "old")}},
                                  .Tracks = {Track{.VideoId = "dQw4w9WgXcQ", .ThumbnailUrl = "https://lh3.googleusercontent.com/t=w60-h60-l90-rj"}}});
    ShelfPage Fresh = Shown;
    Fresh.Shelves[0].Cards[0].ThumbnailUrl = Signed("PLa", "new");
    Fresh.Shelves[0].Cards[1].ThumbnailUrl = Signed("PLother", "new"); // a new picture for B
    Fresh.Shelves[0].Tracks[0].ThumbnailUrl = "https://lh3.googleusercontent.com/t=w120-h120-l90-rj";
    ArtworkIdentity::KeepShown(Shown, Fresh);
    EXPECT_EQ(Fresh.Shelves[0].Cards[0].ThumbnailUrl, Signed("PLa", "old"));
    EXPECT_EQ(Fresh.Shelves[0].Cards[1].ThumbnailUrl, Signed("PLother", "new")) << "a changed picture is taken";
    EXPECT_EQ(Fresh.Shelves[0].Tracks[0].ThumbnailUrl, "https://lh3.googleusercontent.com/t=w60-h60-l90-rj");

    // The engine keeps a signed URL on disk only while its picture is in the thumbnail cache.
    ShelfPage Again = Shown;
    Again.Shelves[0].Cards[0].ThumbnailUrl = Signed("PLa", "newer");
    ArtworkIdentity::KeepShown(Shown, Again, [](const std::string& Url) { return !ArtworkIdentity::IsSigned(Url); });
    EXPECT_EQ(Again.Shelves[0].Cards[0].ThumbnailUrl, Signed("PLa", "newer")) << "not held: the fresh signature is stored";
}

TEST(ArtworkIdentity, AlbumsAndArtistsKeepTheirCoverTracksAndShelves) {
    Album Shown;
    Shown.ThumbnailUrl = "https://lh3.googleusercontent.com/cover=w544-h544-l90-rj";
    Shown.Tracks = {Track{.VideoId = "aaaaaaaaaaa", .ThumbnailUrl = "https://i.ytimg.com/vi/aaaaaaaaaaa/hq.jpg?sqp=1"}};
    Shown.MoreShelves = {Shelf{.Title = "Other versions", .Cards = {Card{.Kind = ItemKind::Album, .Title = "Deluxe", .BrowseId = "MPREb_d", .ThumbnailUrl = "https://lh3.googleusercontent.com/d=w226-h226"}}}};
    Album Fresh = Shown;
    Fresh.ThumbnailUrl = "https://lh3.googleusercontent.com/cover=w1200-h1200-l90-rj";
    Fresh.Tracks[0].ThumbnailUrl = "https://i.ytimg.com/vi/aaaaaaaaaaa/hq.jpg?sqp=2";
    Fresh.MoreShelves[0].Cards[0].ThumbnailUrl = "https://lh3.googleusercontent.com/d=w544-h544";
    ArtworkIdentity::KeepShown(Shown, Fresh);
    EXPECT_EQ(Fresh.ThumbnailUrl, Shown.ThumbnailUrl);
    EXPECT_EQ(Fresh.Tracks[0].ThumbnailUrl, Shown.Tracks[0].ThumbnailUrl);
    EXPECT_EQ(Fresh.MoreShelves[0].Cards[0].ThumbnailUrl, Shown.MoreShelves[0].Cards[0].ThumbnailUrl);

    Artist Was;
    Was.ThumbnailUrl = "https://yt3.googleusercontent.com/face=w544-h544-p-l90-rj";
    Was.Shelves = {Shelf{.Title = "Albums", .Cards = {Card{.Kind = ItemKind::Album, .Title = "One", .BrowseId = "MPREb_1", .ThumbnailUrl = "https://lh3.googleusercontent.com/one=w226-h226"}}}};
    Artist Now = Was;
    Now.ThumbnailUrl = "https://yt3.googleusercontent.com/face=w2880-h1200-p-l90-rj";
    Now.Shelves[0].Cards[0].ThumbnailUrl = "https://lh3.googleusercontent.com/one=w544-h544";
    ArtworkIdentity::KeepShown(Was, Now);
    EXPECT_EQ(Now.ThumbnailUrl, Was.ThumbnailUrl);
    EXPECT_EQ(Now.Shelves[0].Cards[0].ThumbnailUrl, Was.Shelves[0].Cards[0].ThumbnailUrl);
}

TEST(ThumbnailCache, HoldsTellsWhetherAPictureIsCachedWithoutFetching) {
    const auto Dir = Testing::TestTempDir("ytm-thumb-holds-test");
    std::filesystem::remove_all(Dir);
    int Fetches = 0;
    ThumbnailCache Cache(Dir, [&](const std::string&, const std::stop_token&) -> Result<std::string> {
        ++Fetches;
        return std::string("\x89PNG fake", 9);
    });
    const std::string Url = "https://i.ytimg.com/vi/aaaaaaaaaaa/hq.jpg?sqp=1";
    EXPECT_FALSE(Cache.Holds(Url, 0));
    EXPECT_EQ(Fetches, 0) << "a check never fetches";
    ASSERT_TRUE(Cache.Get(Url, 0));
    EXPECT_TRUE(Cache.Holds(Url, 0));
    EXPECT_FALSE(Cache.Holds("https://i.ytimg.com/vi/aaaaaaaaaaa/hq.jpg?sqp=2", 0)) << "keyed by the full URL";
    ThumbnailCache Reopened(Dir, [&](const std::string&, const std::stop_token&) -> Result<std::string> { return MakeError(ErrorCode::HttpError, "offline"); });
    EXPECT_TRUE(Reopened.Holds(Url, 0)) << "on disk";
    std::filesystem::remove_all(Dir);
}
