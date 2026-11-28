#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Core/Paths.h"

using namespace unsignedhx;
using nlohmann::json;

namespace {
    /** A listed row with a key made from a synthetic user id (and page id for a brand account). */
    AccountListEntry Row(const int AuthUser, const std::string& UserId, const std::string& PageId = {}, const std::string& Name = {}) {
        AccountListEntry E;
        E.Identity = *AccountIdentity::Make(AuthUser, PageId);
        E.AccountKey = AccountDirectory::MakeAccountKey(UserId, PageId);
        E.Name = Name;
        return E;
    }

    const std::string Ann = "200000000000000000001";  // the original first account
    const std::string Ben = "200000000000000000002";  // added later: Google made him authuser=0
    const std::string Page = "100000000000000000001"; // Ann's brand account

    /** The session before the reorder: Ann at 0 (with her brand account), Ben at 1. */
    std::vector<AccountListEntry> BeforeReorder() { return {Row(0, Ann, {}, "Ann"), Row(0, Ann, Page, "Ann's channel"), Row(1, Ben, {}, "Ben")}; }
    /** After Google renumbered: Ben at 0, Ann (and her brand) at 1. */
    std::vector<AccountListEntry> AfterReorder() { return {Row(0, Ben, {}, "Ben"), Row(1, Ann, {}, "Ann"), Row(1, Ann, Page, "Ann's channel")}; }
} // namespace

// --- Directory and storage names ---

TEST(AccountDirectory, FirstListMakesAuthUserZeroTheLegacyOwnerAndNamesTheOthersByKey) {
    AccountDirectory Directory;
    const AccountIdentity Second = *AccountIdentity::Make(1);
    EXPECT_EQ(Directory.StorageSuffix(Second), Second.StorageSuffix()) << "no mapping yet: index-based names, as in 1.7.3";
    EXPECT_EQ(Directory.StorageSuffix(AccountIdentity{}), "");

    ASSERT_TRUE(Directory.Update(BeforeReorder()));
    EXPECT_EQ(Directory.GetLegacyOwner(), AccountDirectory::MakeAccountKey(Ann, ""));
    EXPECT_EQ(Directory.StorageSuffix(AccountIdentity{}), "") << "Ann keeps metadata.json, queue.json, listening.db";
    EXPECT_EQ(Directory.StorageSuffix(Second), "-" + AccountDirectory::MakeAccountKey(Ben, ""));
    EXPECT_FALSE(Directory.Update(BeforeReorder())) << "nothing changed: no write";

    // Google renumbers: the owner stays Ann, so Ben (now at 0) no longer opens her files.
    ASSERT_TRUE(Directory.Update(AfterReorder()));
    EXPECT_EQ(Directory.GetLegacyOwner(), AccountDirectory::MakeAccountKey(Ann, ""));
    EXPECT_EQ(Directory.StorageSuffix(AccountIdentity{}), "-" + AccountDirectory::MakeAccountKey(Ben, ""));
    EXPECT_EQ(Directory.StorageSuffix(Second), "") << "Ann's files followed her to authuser=1";
    EXPECT_EQ(Directory.IdentityOf(AccountDirectory::MakeAccountKey(Ann, Page)), *AccountIdentity::Make(1, Page));
}

TEST(AccountDirectory, AListWithoutKeysKeepsTheLastMapping) {
    AccountDirectory Directory;
    ASSERT_TRUE(Directory.Update(BeforeReorder()));
    std::vector<AccountListEntry> Keyless = AfterReorder();
    for (AccountListEntry& E : Keyless) {
        E.AccountKey.clear(); // parser drift
    }
    EXPECT_FALSE(Directory.Update(Keyless));
    EXPECT_EQ(Directory.KeyOf(AccountIdentity{}), AccountDirectory::MakeAccountKey(Ann, ""));
}

TEST(AccountDirectory, ForgettingKeepsTheLegacyOwner) {
    AccountDirectory Directory;
    ASSERT_TRUE(Directory.Update(BeforeReorder()));
    Directory.ForgetKnown();
    EXPECT_TRUE(Directory.GetKnown().empty());
    EXPECT_FALSE(Directory.GetLegacyOwner().empty());
    EXPECT_EQ(Directory.StorageSuffix(*AccountIdentity::Make(1)), AccountIdentity::Make(1)->StorageSuffix());
}

TEST(AccountDirectory, RoundTripsAndDropsHostileRows) {
    AccountDirectory Directory;
    ASSERT_TRUE(Directory.Update(BeforeReorder()));
    const auto Back = AccountDirectory::FromJson(Directory.ToJson());
    ASSERT_TRUE(Back);
    EXPECT_EQ(Back->GetKnown(), Directory.GetKnown());
    EXPECT_EQ(Back->GetLegacyOwner(), Directory.GetLegacyOwner());
    EXPECT_EQ(Directory.ToJson().dump().find(Ann), std::string::npos) << "raw user ids are never stored";

    const json Hostile = json::parse(R"({
        "legacy_owner": "../../evil",
        "known": [
            {"auth_user": 0, "page_id": "", "key": "0123456789abcdef"},
            {"auth_user": 12, "page_id": "", "key": "1123456789abcdef"},
            {"auth_user": 1, "page_id": "../x", "key": "2123456789abcdef"},
            {"auth_user": 2, "page_id": "", "key": "NOT-A-KEY"},
            {"auth_user": "3", "page_id": "", "key": "3123456789abcdef"},
            {"auth_user": 0, "page_id": "", "key": "4123456789abcdef"},
            {"auth_user": 4, "page_id": "", "key": "0123456789abcdef"},
            {"auth_user": 5, "page_id": 7, "key": "5123456789abcdef"},
            "row",
            {"auth_user": 6, "key": "6123456789abcdef"}
        ]
    })");
    const auto Parsed = AccountDirectory::FromJson(Hostile);
    ASSERT_TRUE(Parsed);
    EXPECT_TRUE(Parsed->GetLegacyOwner().empty());
    ASSERT_EQ(Parsed->GetKnown().size(), 2u); // the first row, and a row without page_id (Google account)
    EXPECT_EQ(Parsed->GetKnown()[1].Identity, *AccountIdentity::Make(6));
    EXPECT_FALSE(AccountDirectory::FromJson(json::array()));
}

TEST(AccountDirectory, LoadAndSaveThroughTheDataFolder) {
    const std::filesystem::path File = Paths::GetDataDir() / "accounts-directory-test.json";
    std::error_code Ec;
    std::filesystem::remove(File, Ec);
    EXPECT_TRUE(AccountDirectory::Load(File).GetKnown().empty()) << "missing file: empty";

    AccountDirectory Directory;
    ASSERT_TRUE(Directory.Update(BeforeReorder()));
    ASSERT_TRUE(Directory.Save(File));
    EXPECT_EQ(AccountDirectory::Load(File).GetKnown(), Directory.GetKnown());

    {
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        Out << "{ not json";
    }
    EXPECT_TRUE(AccountDirectory::Load(File).GetKnown().empty()) << "broken file: empty, never fatal";
    {
        std::ofstream Out(File, std::ios::binary | std::ios::trunc);
        Out << std::string(70 * 1024, ' ');
    }
    EXPECT_TRUE(AccountDirectory::Load(File).GetKnown().empty()) << "oversized file: ignored";
    std::filesystem::remove(File, Ec);
}

// --- The startup rule ---

TEST(StartIdentity, TheDefaultAccountWinsWhereverItIsNow) {
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    const std::string BenKey = AccountDirectory::MakeAccountKey(Ben, "");

    // Remembered: Ann at 0. Default: Ben, now at 0 after the reorder.
    const StartIdentityChoice Choice = AccountDirectory::ChooseStartIdentity(BenKey, AccountIdentity{}, Cached, AfterReorder());
    EXPECT_EQ(Choice.Why, StartIdentityChoice::Rule::Default);
    EXPECT_EQ(Choice.Target, AccountIdentity{});
    EXPECT_FALSE(Choice.bDegraded);
    EXPECT_FALSE(Choice.bDefaultMissing);

    // A disabled default doesn't count.
    std::vector<AccountListEntry> Disabled = AfterReorder();
    Disabled[0].bDisabled = true;
    const StartIdentityChoice Greyed = AccountDirectory::ChooseStartIdentity(BenKey, *AccountIdentity::Make(1), Cached, Disabled);
    EXPECT_TRUE(Greyed.bDefaultMissing);
}

TEST(StartIdentity, TheRememberedAccountIsFollowedToItsNewIndex) {
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    // Ann was remembered at 0; Google moved her to 1.
    const StartIdentityChoice Ann0 = AccountDirectory::ChooseStartIdentity({}, AccountIdentity{}, Cached, AfterReorder());
    EXPECT_EQ(Ann0.Why, StartIdentityChoice::Rule::Reanchored);
    EXPECT_EQ(Ann0.Target, *AccountIdentity::Make(1));
    EXPECT_FALSE(Ann0.bDegraded);

    // Her brand account too.
    const StartIdentityChoice Channel = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(0, Page), Cached, AfterReorder());
    EXPECT_EQ(Channel.Target, *AccountIdentity::Make(1, Page));

    // Nothing moved: stays, not degraded.
    const StartIdentityChoice Same = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(1), Cached, BeforeReorder());
    EXPECT_EQ(Same.Why, StartIdentityChoice::Rule::Remembered);
    EXPECT_EQ(Same.Target, *AccountIdentity::Make(1));
}

TEST(StartIdentity, AMissingDefaultOpensTheRememberedAccountWithANotice) {
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    const std::vector<AccountListEntry> AnnOnly = {Row(0, Ann, {}, "Ann")};
    const StartIdentityChoice Choice = AccountDirectory::ChooseStartIdentity(AccountDirectory::MakeAccountKey(Ben, ""), AccountIdentity{}, Cached, AnnOnly);
    EXPECT_TRUE(Choice.bDefaultMissing);
    EXPECT_FALSE(Choice.bDegraded);
    EXPECT_EQ(Choice.Target, AccountIdentity{});
}

TEST(StartIdentity, AGoneAccountFallsBackAsAWhole) {
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    const std::vector<AccountListEntry> AnnOnly = {Row(0, Ann, {}, "Ann")};

    // Ben (remembered at 1) signed out of the session: the first account, degraded.
    const StartIdentityChoice BenGone = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(1), Cached, AnnOnly);
    EXPECT_EQ(BenGone.Why, StartIdentityChoice::Rule::Fallback);
    EXPECT_TRUE(BenGone.bDegraded);
    EXPECT_EQ(BenGone.Target, AccountIdentity{});

    // Ann's brand account is gone, Ann is not: her own Google account, wherever she is.
    const std::vector<AccountListEntry> AnnMoved = {Row(0, Ben, {}, "Ben"), Row(1, Ann, {}, "Ann")};
    const StartIdentityChoice ChannelGone = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(0, Page), Cached, AnnMoved);
    EXPECT_TRUE(ChannelGone.bDegraded);
    EXPECT_EQ(ChannelGone.Target, *AccountIdentity::Make(1));
}

TEST(StartIdentity, WithoutAMappingTheIndexRuleOf173Applies) {
    const AccountDirectory Empty;
    const StartIdentityChoice Stays = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(1), Empty, AfterReorder());
    EXPECT_EQ(Stays.Target, *AccountIdentity::Make(1));
    EXPECT_FALSE(Stays.bDegraded);

    const StartIdentityChoice Gone = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(5), Empty, AfterReorder());
    EXPECT_TRUE(Gone.bDegraded);
    EXPECT_TRUE(Gone.Target.IsDefault());

    // A mapping exists but this list carries no keys (parser drift): also the index rule, never a false "gone".
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    std::vector<AccountListEntry> Keyless = BeforeReorder();
    for (AccountListEntry& E : Keyless) {
        E.AccountKey.clear();
    }
    const StartIdentityChoice Drift = AccountDirectory::ChooseStartIdentity({}, *AccountIdentity::Make(1), Cached, Keyless);
    EXPECT_EQ(Drift.Target, *AccountIdentity::Make(1));
    EXPECT_FALSE(Drift.bDegraded);
}

// --- v16: accounts removed from Unrecorded ---

TEST(AccountDirectory, RemovedAccountsRoundTripAndSurviveForgetting) {
    AccountDirectory D;
    ASSERT_TRUE(D.Update(BeforeReorder()));
    const std::string BenKey = AccountDirectory::MakeAccountKey(Ben, {});
    EXPECT_TRUE(D.MarkRemoved(BenKey));
    EXPECT_FALSE(D.MarkRemoved(BenKey)) << "already removed";
    EXPECT_FALSE(D.MarkRemoved("not-a-key"));
    EXPECT_TRUE(D.IsRemoved(BenKey));
    EXPECT_FALSE(D.IsRemoved(AccountDirectory::MakeAccountKey(Ann, {})));
    EXPECT_FALSE(D.IsRemoved(""));

    // A new session forgets who sat where, but not what the user removed.
    D.ForgetKnown();
    EXPECT_TRUE(D.IsRemoved(BenKey));

    auto Back = AccountDirectory::FromJson(D.ToJson());
    ASSERT_TRUE(Back);
    EXPECT_TRUE(Back->IsRemoved(BenKey));
    EXPECT_TRUE(Back->Restore(BenKey));
    EXPECT_FALSE(Back->IsRemoved(BenKey));
    EXPECT_FALSE(Back->Restore(BenKey));
    EXPECT_FALSE(Back->ToJson().contains("removed")) << "nothing written when nothing is removed";

    Back->MarkRemoved(BenKey);
    Back->ClearRemoved();
    EXPECT_TRUE(Back->GetRemoved().empty());
}

TEST(AccountDirectory, HostileRemovedEntriesAreDropped) {
    const std::string Good = AccountDirectory::MakeAccountKey(Ann, {});
    json Doc = {{"version", 1}, {"removed", json::array({Good, Good, "../../evil", 7, "ABCDEF0123456789", nullptr})}};
    auto D = AccountDirectory::FromJson(Doc);
    ASSERT_TRUE(D);
    ASSERT_EQ(D->GetRemoved().size(), 1u) << "one valid key, duplicates and junk dropped";
    EXPECT_EQ(D->GetRemoved()[0], Good);

    json NotArray = {{"version", 1}, {"removed", "x"}};
    auto E = AccountDirectory::FromJson(NotArray);
    ASSERT_TRUE(E);
    EXPECT_TRUE(E->GetRemoved().empty());
}

TEST(AccountDirectory, SuffixOfKeyNamesOnlyThatAccountsFiles) {
    AccountDirectory D;
    EXPECT_EQ(D.SuffixOfKey(AccountDirectory::MakeAccountKey(Ann, {})), "") << "owner undecided: no claim";
    ASSERT_TRUE(D.Update(BeforeReorder())); // Ann at 0 becomes the legacy owner
    EXPECT_EQ(D.SuffixOfKey(AccountDirectory::MakeAccountKey(Ann, {})), "");
    const std::string BenKey = AccountDirectory::MakeAccountKey(Ben, {});
    EXPECT_EQ(D.SuffixOfKey(BenKey), "-" + BenKey);
    EXPECT_EQ(D.SuffixOfKey("nope"), "");
}

TEST(StartIdentity, ARemovedAccountIsNeverChosenWhenTheCallerFiltersIt) {
    // The engine passes only the usable rows; a removed default is then "missing", never opened.
    AccountDirectory Cached;
    ASSERT_TRUE(Cached.Update(BeforeReorder()));
    const std::string BenKey = AccountDirectory::MakeAccountKey(Ben, {});
    const std::vector<AccountListEntry> Usable = {Row(0, Ann, {}, "Ann"), Row(0, Ann, Page, "Ann's channel")};
    const StartIdentityChoice C = AccountDirectory::ChooseStartIdentity(BenKey, AccountIdentity{}, Cached, Usable);
    EXPECT_TRUE(C.bDefaultMissing);
    EXPECT_EQ(C.Target, AccountIdentity{});
}
