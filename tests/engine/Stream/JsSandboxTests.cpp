#include <gtest/gtest.h>

#include "engine/Public/Stream/JsSandbox.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::filesystem::path BoxPath() {
        // Tests run from build/<preset>/tests; the box is built into build/<preset>/jsbox.
        auto Here = JsSandbox::DefaultExePath().parent_path();
        return Here.parent_path() / "jsbox" / "ytm-jsbox.exe";
    }
} // namespace

TEST(JsSandbox, LoadsAndCallsFunctions) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function swap(a){var b=a.split('');var c=b[0];b[0]=b[2];b[2]=c;return b.join('')}"));
    auto R = Box.Call("swap", {"abcdef"});
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_EQ(*R, "cbadef");
}

TEST(JsSandbox, HasNoHostAccess) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function probe(){return [typeof std, typeof os, typeof require, typeof fetch, typeof XMLHttpRequest, typeof process].join(',')}"));
    EXPECT_EQ(*Box.Call("probe", {}), "undefined,undefined,undefined,undefined,undefined,undefined");
}

TEST(JsSandbox, InfiniteLoopIsInterruptedAndBoxStaysUsable) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function spin(){ while(true){} }"));
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_FALSE(Box.Call("spin", {}, 300ms));
    EXPECT_LT(std::chrono::steady_clock::now() - Start, 3s);
    ASSERT_TRUE(Box.Load("function ok(){return 'alive'}"));
    EXPECT_EQ(*Box.Call("ok", {}), "alive");
}

TEST(JsSandbox, MemoryBombHitsTheCapAndBoxRecovers) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function bomb(){var a=[];while(true){a.push(new Array(1e6).fill(7))}}"));
    EXPECT_FALSE(Box.Call("bomb", {}, 10'000ms));
    // Whether the JS heap cap or the job's process cap fired, the next call must work.
    ASSERT_TRUE(Box.Load("function ok(){return 'recovered'}"));
    EXPECT_EQ(*Box.Call("ok", {}), "recovered");
}

TEST(JsSandbox, ChildReallyRunsAtLowIntegrityInsideTheJob) {
    JsSandbox Box(BoxPath());
    auto Rid = Box.GetChildIntegrityRid();
    ASSERT_TRUE(Rid) << Rid.error().ToString();
    EXPECT_EQ(*Rid, 0x1000u) << "SECURITY_MANDATORY_LOW_RID";
    auto InJob = Box.IsChildInJob();
    ASSERT_TRUE(InJob);
    EXPECT_TRUE(*InJob);
}

// M6 security pass: low integrity alone still allows reading the user's files, DPAPI and
// sockets. The box must be an AppContainer with no capabilities, unable to spawn processes,
// loading Microsoft-signed DLLs only. Checked on the real child, not assumed.
TEST(JsSandbox, ChildIsACapabilitylessAppContainerWithMitigations) {
    JsSandbox Box(BoxPath());
    auto State = Box.Inspect();
    ASSERT_TRUE(State) << State.error().ToString();
    EXPECT_TRUE(State->bAppContainer);
    EXPECT_EQ(State->CapabilityCount, 0u) << "no internetClient, no library/profile capability";
    EXPECT_TRUE(State->bChildProcessesBlocked);
    EXPECT_TRUE(State->bMicrosoftSignedOnly);
    // And it still works.
    ASSERT_TRUE(Box.Load("function twice(s){return s+s}"));
    EXPECT_EQ(*Box.Call("twice", {"ab"}), "abab");
}

TEST(JsSandbox, ResetDropsLoadedCodeAndMissingBoxIsAnError) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function f(){return 1}"));
    ASSERT_TRUE(Box.Reset());
    EXPECT_FALSE(Box.Call("f", {}));
    JsSandbox Missing("C:\\definitely\\not\\here\\ytm-jsbox.exe");
    EXPECT_EQ(Missing.Load("1").error().Code, ErrorCode::NotFound);
}
