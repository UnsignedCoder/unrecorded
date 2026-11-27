#include <gtest/gtest.h>

#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Auth/AccountIdentity.h"
#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Auth/SapisidHash.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Net/HttpClient.h"

using namespace unsignedhx;
using nlohmann::json;

namespace {
    json LoadSynthetic(const char* Name) {
        std::ifstream File(std::string(YTM_TEST_FIXTURES_DIR) + "/synthetic/" + Name, std::ios::binary);
        return json::parse(File);
    }

    CookieJar SignedInJar() {
        CookieJar Jar;
        Jar.Set("SAPISID", "synthetic-sapisid");
        Jar.Set("__Secure-3PAPISID", "synthetic-3p");
        Jar.Set("SID", "synthetic-sid");
        return Jar;
    }
} // namespace

// --- AccountIdentity ---

TEST(AccountIdentity, ValidatesIndexAndPageId) {
    EXPECT_TRUE(AccountIdentity::Make(0));
    EXPECT_TRUE(AccountIdentity::Make(9, "100000000000000000001"));
    EXPECT_FALSE(AccountIdentity::Make(-1));
    EXPECT_FALSE(AccountIdentity::Make(10));
    EXPECT_FALSE(AccountIdentity::Make(0, "12345"));                 // too short
    EXPECT_FALSE(AccountIdentity::Make(0, "1000000000000000000a1"));  // not digits
    EXPECT_FALSE(AccountIdentity::Make(0, "../100000000000000000001"));
    EXPECT_FALSE(AccountIdentity::Make(0, std::string(33, '1')));    // too long
}

TEST(AccountIdentity, DefaultKeepsLegacyFileNamesOthersGetAHashedSuffix) {
    const AccountIdentity Default;
    EXPECT_TRUE(Default.IsDefault());
    EXPECT_EQ(Default.StorageSuffix(), "");

    const AccountIdentity Second = *AccountIdentity::Make(1);
    const AccountIdentity Brand = *AccountIdentity::Make(0, "100000000000000000001");
    EXPECT_EQ(Second.StorageSuffix().size(), 17u); // "-" + 16 hex
    EXPECT_NE(Second.StorageSuffix(), Brand.StorageSuffix());
    EXPECT_EQ(Brand.StorageSuffix(), AccountIdentity::Make(0, "100000000000000000001")->StorageSuffix()); // stable
    EXPECT_EQ(Brand.StorageSuffix().find("100000000000000000001"), std::string::npos); // the page id never reaches a file name
}

// --- Accounts list parser (fixture) ---

TEST(AccountsList, ParsesGoogleAndBrandAccountsAndDropsInvalidIds) {
    const auto List = AccountManager::ParseAccountsList(LoadSynthetic("accounts_list.json"));
    ASSERT_TRUE(List) << List.error().ToString();
    ASSERT_EQ(List->size(), 5u); // 3 invalid items dropped, the link renderer ignored; "Bad user id" kept without a key

    const AccountListEntry& Main = (*List)[0];
    EXPECT_TRUE(Main.Identity.IsDefault());
    EXPECT_TRUE(Main.bSelected);
    EXPECT_TRUE(Main.bHasChannel);
    EXPECT_EQ(Main.Name, "Test Listener");
    EXPECT_EQ(Main.Handle, "@test_listener");
    EXPECT_EQ(Main.Byline, "No subscribers");
    EXPECT_EQ(Main.PhotoUrl, "https://yt3.ggpht.com/synthetic-avatar-0=s48");

    const AccountListEntry& Brand = (*List)[1];
    EXPECT_EQ(Brand.Identity.AuthUser, 0);
    EXPECT_EQ(Brand.Identity.PageId, "100000000000000000001");
    EXPECT_FALSE(Brand.bSelected);
    EXPECT_EQ(Brand.Handle, "@test_brand");
    EXPECT_EQ(Brand.PhotoUrl, "https://yt3.ggpht.com/synthetic-avatar-b1=s88"); // the largest

    // Page id from a delegated datasyncIdToken only; control characters stripped; http avatar refused.
    const AccountListEntry& Second = (*List)[2];
    EXPECT_EQ(Second.Identity.PageId, "100000000000000000002");
    EXPECT_EQ(Second.Name, "Second BrandChannel");
    EXPECT_EQ(Second.PhotoUrl, "");

    const AccountListEntry& Other = (*List)[3];
    EXPECT_EQ(Other.Identity.AuthUser, 1); // from the top-level authuser=, not the encoded one inside next=
    EXPECT_FALSE(Other.Identity.IsBrand());
    EXPECT_FALSE(Other.bHasChannel);
}

TEST(AccountsList, AcceptsTheWebPagesAccountSwitcherWrapper) {
    // music.youtube.com/getAccountSwitcherEndpoint answers {"code":"SUCCESS","data":{...same...}} (recon 2026-11-27).
    const json Wrapped = {{"code", "SUCCESS"}, {"data", LoadSynthetic("accounts_list.json")}};
    const auto List = AccountManager::ParseAccountsList(Wrapped);
    ASSERT_TRUE(List);
    EXPECT_EQ(List->size(), 5u);
}

// --- Stable account keys (v13): who, not where ---

TEST(AccountKey, GoogleAndBrandRowsGetAKeyFromTheirUserIdAndPageId) {
    const auto List = AccountManager::ParseAccountsList(LoadSynthetic("accounts_list.json"));
    ASSERT_TRUE(List);
    const AccountListEntry& Main = (*List)[0];
    const AccountListEntry& Brand = (*List)[1];
    const AccountListEntry& Second = (*List)[2];
    const AccountListEntry& Other = (*List)[3];
    EXPECT_EQ(Main.AccountKey, AccountDirectory::MakeAccountKey("200000000000000000001", ""));
    EXPECT_EQ(Brand.AccountKey, AccountDirectory::MakeAccountKey("200000000000000000001", "100000000000000000001")); // owner's id from the delegated datasync id
    EXPECT_EQ(Second.AccountKey, AccountDirectory::MakeAccountKey("200000000000000000001", "100000000000000000002"));
    EXPECT_EQ(Other.AccountKey, AccountDirectory::MakeAccountKey("200000000000000000002", ""));
    for (const AccountListEntry* Row : {&Main, &Brand, &Second, &Other}) {
        EXPECT_TRUE(AccountDirectory::IsValidKey(Row->AccountKey)) << Row->Name;
        EXPECT_EQ(Row->AccountKey.find("2000000000"), std::string::npos) << "only the hash, never the raw id";
    }
    EXPECT_NE(Main.AccountKey, Brand.AccountKey) << "a brand account and its owner are different people";
    EXPECT_NE(Brand.AccountKey, Second.AccountKey);
    EXPECT_NE(Main.AccountKey, Other.AccountKey);
}

TEST(AccountKey, TheSameAccountAtAnotherAuthUserKeepsItsKey) {
    // The session order shifted (an account in front signed out, or the session was rebuilt): "Other" is now authuser=0.
    json Section = LoadSynthetic("accounts_list.json")["actions"][0]["getMultiPageMenuAction"]["menu"]["multiPageMenuRenderer"]["sections"][1];
    const auto Before = AccountManager::ParseAccountsList(Section);
    ASSERT_TRUE(Before);
    json& Tokens = Section["accountSectionListRenderer"]["contents"][0]["accountItemSectionRenderer"]["contents"][0]["accountItem"]["serviceEndpoint"]
                          ["selectActiveIdentityEndpoint"]["supportedTokens"];
    Tokens[1]["accountSigninToken"]["signinUrl"] = "/signin?action_handle_signin=true&authuser=0&next=https%3A%2F%2Fmusic.youtube.com%2F";
    const auto After = AccountManager::ParseAccountsList(Section);
    ASSERT_TRUE(After);
    EXPECT_EQ((*Before)[0].Identity.AuthUser, 1);
    EXPECT_EQ((*After)[0].Identity.AuthUser, 0);
    EXPECT_EQ((*After)[0].AccountKey, (*Before)[0].AccountKey);

    // Without a datasyncIdToken the obfuscated gaia id gives the same key.
    Tokens.erase(2);
    const auto GaiaOnly = AccountManager::ParseAccountsList(Section);
    ASSERT_TRUE(GaiaOnly);
    EXPECT_EQ((*GaiaOnly)[0].AccountKey, (*Before)[0].AccountKey);
}

TEST(AccountKey, InvalidUserIdsLeaveTheKeyEmpty) {
    const auto List = AccountManager::ParseAccountsList(LoadSynthetic("accounts_list.json"));
    ASSERT_TRUE(List);
    const AccountListEntry& Bad = (*List)[4];
    EXPECT_EQ(Bad.Name, "Bad user id");
    EXPECT_EQ(Bad.Identity.AuthUser, 3);
    EXPECT_TRUE(Bad.AccountKey.empty());

    EXPECT_EQ(AccountDirectory::MakeAccountKey("", ""), "");
    EXPECT_EQ(AccountDirectory::MakeAccountKey("12a", ""), "");
    EXPECT_EQ(AccountDirectory::MakeAccountKey(std::string(65, '1'), ""), "");
    EXPECT_EQ(AccountDirectory::MakeAccountKey("1", "../../etc"), "");
    EXPECT_EQ(AccountDirectory::MakeAccountKey(std::string(64, '1'), "").size(), 16u);
    EXPECT_TRUE(AccountDirectory::IsValidKey("0123456789abcdef"));
    EXPECT_FALSE(AccountDirectory::IsValidKey("0123456789ABCDEF"));
    EXPECT_FALSE(AccountDirectory::IsValidKey("0123456789abcde"));
    EXPECT_FALSE(AccountDirectory::IsValidKey("0123456789abcdeg"));
}

TEST(AccountsList, RejectsUnknownShapesAndAllInvalidLists) {
    EXPECT_FALSE(AccountManager::ParseAccountsList(json::parse(R"({"actions":[]})")));
    EXPECT_FALSE(AccountManager::ParseAccountsList(json::parse(R"([1,2,3])")));
    const json OnlyBad = json::parse(R"({"a":{"accountItem":{"serviceEndpoint":{"selectActiveIdentityEndpoint":{"supportedTokens":[{"accountSigninToken":{"signinUrl":"/signin?authuser=x"}}]}}}}})");
    EXPECT_FALSE(AccountManager::ParseAccountsList(OnlyBad));
}

TEST(AccountsList, MergesDuplicatesAndBoundsDepth) {
    json Item = LoadSynthetic("accounts_list.json")["actions"][0]["getMultiPageMenuAction"]["menu"]["multiPageMenuRenderer"]["sections"][1];
    json Twice = json::array({Item, Item});
    const auto List = AccountManager::ParseAccountsList(Twice);
    ASSERT_TRUE(List);
    EXPECT_EQ(List->size(), 1u);

    json Deep = json::object();
    json* Cursor = &Deep;
    for (int I = 0; I < 50; ++I) {
        (*Cursor)["n"] = json::object();
        Cursor = &(*Cursor)["n"];
    }
    (*Cursor)["accountItem"] = Item; // below the search depth: not found, no stack blow-up
    EXPECT_FALSE(AccountManager::ParseAccountsList(Deep));
}

// --- Stale identity (security: a lost brand account degrades instead of failing every request) ---

TEST(StaleIdentity, ListedIdentityStaysAndALostBrandFallsBackToItsGoogleAccount) {
    const auto List = AccountManager::ParseAccountsList(LoadSynthetic("accounts_list.json"));
    ASSERT_TRUE(List);
    EXPECT_FALSE(AccountManager::ChooseFallback({}, *List)) << "the default identity is never stale";
    EXPECT_FALSE(AccountManager::ChooseFallback(*AccountIdentity::Make(0, "100000000000000000001"), *List));
    EXPECT_FALSE(AccountManager::ChooseFallback(*AccountIdentity::Make(1), *List));

    const auto LostBrandOfSecond = AccountManager::ChooseFallback(*AccountIdentity::Make(1, "100000000000000000099"), *List);
    ASSERT_TRUE(LostBrandOfSecond);
    EXPECT_EQ(*LostBrandOfSecond, *AccountIdentity::Make(1)) << "its own Google account is still signed in";

    const auto LostGoogleAccount = AccountManager::ChooseFallback(*AccountIdentity::Make(5), *List);
    ASSERT_TRUE(LostGoogleAccount);
    EXPECT_TRUE(LostGoogleAccount->IsDefault());

    const auto LostBrandOfLostAccount = AccountManager::ChooseFallback(*AccountIdentity::Make(6, "100000000000000000001"), *List);
    ASSERT_TRUE(LostBrandOfLostAccount);
    EXPECT_TRUE(LostBrandOfLostAccount->IsDefault());

    std::vector<AccountListEntry> Disabled = *List;
    Disabled[1].bDisabled = true; // greyed out in YouTube's own switcher
    const auto Greyed = AccountManager::ChooseFallback(Disabled[1].Identity, Disabled);
    ASSERT_TRUE(Greyed);
    EXPECT_TRUE(Greyed->IsDefault());
}

// --- Requests carry the identity ---

TEST(InnerTubeIdentity, ContextCarriesOnBehalfOfUserOnlyForABrandAccount) {
    InnerTubeConfig Config;
    Config.ClientVersion = "1.20261124.13.00";
    const json Plain = InnerTubeClient::BuildContext(Config, "UA");
    EXPECT_FALSE(Plain["user"].contains("onBehalfOfUser"));
    const json Second = InnerTubeClient::BuildContext(Config, "UA", *AccountIdentity::Make(2));
    EXPECT_FALSE(Second["user"].contains("onBehalfOfUser"));
    const json Brand = InnerTubeClient::BuildContext(Config, "UA", *AccountIdentity::Make(1, "100000000000000000001"));
    EXPECT_EQ(Brand["user"]["onBehalfOfUser"], "100000000000000000001");
    EXPECT_EQ(Brand["user"]["lockedSafetyMode"], false);
}

TEST(InnerTubeIdentity, HeadersCarryAuthUserAndPageIdAndTheSameSapisidHash) {
    const CookieJar Jar = SignedInJar();
    constexpr std::int64_t Now = 1700000000;
    HttpRequest Default;
    InnerTubeClient::ApplySessionHeaders(Default, Jar, "https://music.youtube.com", {}, Now);
    EXPECT_EQ(Default.Headers["X-Goog-AuthUser"], "0");
    EXPECT_FALSE(Default.Headers.contains("X-Goog-PageId"));

    HttpRequest Brand;
    InnerTubeClient::ApplySessionHeaders(Brand, Jar, "https://music.youtube.com", *AccountIdentity::Make(3, "100000000000000000001"), Now);
    EXPECT_EQ(Brand.Headers["X-Goog-AuthUser"], "3");
    EXPECT_EQ(Brand.Headers["X-Goog-PageId"], "100000000000000000001");
    // SAPISIDHASH signs the session cookie and the origin, not the account: identical for every identity.
    EXPECT_EQ(Brand.Headers["Authorization"], Default.Headers["Authorization"]);
    EXPECT_EQ(Brand.Headers["Authorization"], SapisidHash::BuildAuthorization(Jar, "https://music.youtube.com", Now));
}

TEST(InnerTubeIdentity, ClientDefaultsToTheFirstAccountAndRemembersTheChoice) {
    HttpClient Http{"test"};
    ContextBootstrap Bootstrap{Http, std::filesystem::temp_directory_path() / "ytm-identity-test-context.json"};
    InnerTubeClient Client{Http, Bootstrap};
    EXPECT_TRUE(Client.GetIdentity().IsDefault());
    Client.SetIdentity(*AccountIdentity::Make(1, "100000000000000000001"));
    EXPECT_EQ(Client.GetIdentity().AuthUser, 1);
    EXPECT_EQ(Client.GetIdentity().PageId, "100000000000000000001");
}

TEST(ContextBootstrapIdentity, CachedConfigRemembersTheAuthUserItWasFetchedFor) {
    InnerTubeConfig Config;
    Config.ClientVersion = "1.2";
    Config.FetchedForAuthUser = 3;
    EXPECT_EQ(InnerTubeConfig::FromJson(Config.ToJson()).FetchedForAuthUser, 3);
    EXPECT_EQ(InnerTubeConfig::FromJson(json::parse(R"({"client_version":"1.2"})")).FetchedForAuthUser, 0); // old cache files
}

// --- Per-identity library ---

TEST(LibraryRebind, RebindEmptiesTheSnapshotAndDropsAStaleSyncResult) {
    const auto Dir = std::filesystem::temp_directory_path() / "ytm-library-rebind";
    std::filesystem::remove_all(Dir);
    LibraryCacheManager Cache(Dir / "metadata.json");
    LibrarySnapshot First;
    First.Playlists.push_back(Playlist{});
    First.Playlists.back().Id = "LM";
    First.Playlists.back().Title = "Liked";
    ASSERT_TRUE(Cache.Publish(First));
    EXPECT_EQ(Cache.GetLibrary()->Playlists.size(), 1u);

    const std::uint64_t SyncStartedAt = Cache.GetEpoch();
    Cache.Rebind(Dir / "metadata-0123456789abcdef.json");
    EXPECT_TRUE(Cache.GetLibrary()->Playlists.empty());
    EXPECT_NE(Cache.GetEpoch(), SyncStartedAt);

    const auto Stale = Cache.Publish(First, SyncStartedAt);
    ASSERT_FALSE(Stale);
    EXPECT_EQ(Stale.error().Code, ErrorCode::Cancelled);
    EXPECT_TRUE(Cache.GetLibrary()->Playlists.empty());
    EXPECT_FALSE(std::filesystem::exists(Dir / "metadata-0123456789abcdef.json"));

    // Back to the first identity: its file is still there.
    Cache.Rebind(Dir / "metadata.json");
    ASSERT_TRUE(Cache.LoadFromDisk());
    EXPECT_EQ(Cache.GetLibrary()->Playlists.size(), 1u);
    std::filesystem::remove_all(Dir);
}
