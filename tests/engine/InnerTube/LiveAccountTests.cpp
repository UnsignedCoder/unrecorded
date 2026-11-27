#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>

#include "engine/Public/InnerTube/AccountManager.h"
#include "tests/engine/InnerTube/LiveSession.h"

using namespace unsignedhx;

// Read-only account switcher checks (1.7.3). Nothing here prints a name, handle, email or id:
// only counts and booleans.

TEST(LiveAccounts, LIVE_ListsTheSessionsAccounts) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 3); // the web endpoint, plus the accounts_list fallback (and its 401 retry) at most
    AccountManager Accounts(Live->Client);
    const auto List = Accounts.FetchAccountsList();
    ASSERT_TRUE(List) << List.error().ToString();
    const auto Brands = std::ranges::count_if(*List, [](const AccountListEntry& E) { return E.Identity.IsBrand(); });
    const auto Selected = std::ranges::count_if(*List, [](const AccountListEntry& E) { return E.bSelected; });
    std::printf("[live] identities: %zu (Google accounts: %zu, brand accounts: %zu, selected: %zu)\n", List->size(),
                List->size() - static_cast<std::size_t>(Brands), static_cast<std::size_t>(Brands), static_cast<std::size_t>(Selected));
    EXPECT_EQ(Selected, 1);
    const auto Active = std::ranges::find_if(*List, [](const AccountListEntry& E) { return E.bSelected; });
    ASSERT_NE(Active, List->end());
    EXPECT_TRUE(Active->Identity.IsDefault()) << "the session's default identity should be the selected one";
    for (const AccountListEntry& Entry : *List) {
        EXPECT_FALSE(Entry.Name.empty());
    }
}

// Switches to another identity and straight back, making read-only account_menu calls only.
// Skips when the session has a single identity. Never mutates anything as another identity.
TEST(LiveAccounts, LIVE_SwitchToAnotherIdentityAndBackReadOnly) {
    YTM_OPEN_LIVE_SESSION(Live);
    LiveTest::RequestBudget Budget(Live->Client, 7);
    AccountManager Accounts(Live->Client);
    const auto List = Accounts.FetchAccountsList();
    ASSERT_TRUE(List) << List.error().ToString();
    const auto Other = std::ranges::find_if(*List, [](const AccountListEntry& E) { return !E.bSelected && !E.bDisabled; });
    if (Other == List->end()) {
        GTEST_SKIP() << "the session has one identity";
    }
    const AccountIdentity Original = Live->Client.GetIdentity();
    const auto Before = Accounts.FetchAccount();
    ASSERT_TRUE(Before) << Before.error().ToString();

    Live->Client.SetIdentity(Other->Identity);
    const auto AsOther = Accounts.FetchAccount();
    Live->Client.SetIdentity(Original); // back first, then assert
    const auto After = Accounts.FetchAccount();

    ASSERT_TRUE(AsOther) << AsOther.error().ToString();
    ASSERT_TRUE(After) << After.error().ToString();
    std::printf("[live] switched to a %s (AuthUser %d): whoami name differs from the original: %s; back: same as before: %s\n",
                Other->Identity.IsBrand() ? "brand account" : "Google account", Other->Identity.AuthUser, AsOther->Name != Before->Name ? "yes" : "no",
                After->Name == Before->Name ? "yes" : "no");
    EXPECT_EQ(AsOther->Name, Other->Name) << "account_menu should answer for the identity we switched to";
    EXPECT_EQ(After->Name, Before->Name);
}
