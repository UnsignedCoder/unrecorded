#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stop_token>
#include <string>
#include <thread>

#include "engine/Public/Auth/PlatformLogin.h"

// The Android sign-in broker (ADR-0347): portable, so it is tested here; the Android self-test
// (tools/android/login-selftest.ps1) drives the same object from the real LoginActivity.
// Fake cookie values only.

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    constexpr const char* SessionHeader = "PREF=f6=40000000; SID=fake-sid; HSID=fake-hsid; SAPISID=fake/sapisid; __Secure-3PAPISID=fake3";

    /** Waits (bounded) until a Run is waiting. */
    bool WaitUntilWaiting(const PlatformLogin& Login) {
        for (int I = 0; I < 500; ++I) {
            if (Login.IsWaiting()) {
                return true;
            }
            std::this_thread::sleep_for(2ms);
        }
        return false;
    }

    std::future<Result<CookieJar>> RunAsync(PlatformLogin& Login, std::stop_token Stop = {}, const bool bAddAccount = false,
                                            const std::chrono::milliseconds Timeout = 10s) {
        return std::async(std::launch::async, [&Login, Stop, bAddAccount, Timeout] { return Login.Run(bAddAccount, Stop, Timeout); });
    }
} // namespace

TEST(PlatformLogin, RunWithoutALauncherFailsAtOnce) {
    PlatformLogin Login;
    const auto Result = Login.Run(false, {}, 1s);
    ASSERT_FALSE(Result);
    EXPECT_EQ(Result.error().Code, ErrorCode::InvalidState);
    EXPECT_FALSE(Login.IsWaiting());
}

TEST(PlatformLogin, AFailingLauncherEndsTheRun) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return false; });
    const auto Result = Login.Run(false, {}, 1s);
    ASSERT_FALSE(Result);
    EXPECT_EQ(Result.error().Code, ErrorCode::Unknown);
    EXPECT_FALSE(Login.IsWaiting());
}

TEST(PlatformLogin, DeliveredHeaderReturnsTheSession) {
    PlatformLogin Login;
    std::atomic<int> Launches{0};
    std::atomic<PlatformLoginMode> Launched{PlatformLoginMode::CookiesFile};
    Login.SetLauncher([&](const PlatformLoginMode Mode) {
        Launched = Mode;
        ++Launches;
        return true;
    });
    auto Pending = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    EXPECT_EQ(Login.GetWaitingMode(), PlatformLoginMode::WebView);
    ASSERT_TRUE(Login.DeliverCookieHeader(SessionHeader));
    const auto Result = Pending.get();
    ASSERT_TRUE(Result) << Result.error().ToString();
    EXPECT_EQ(Result->Get("SAPISID"), "fake/sapisid");
    EXPECT_EQ(Result->Get("SID"), "fake-sid");
    EXPECT_EQ(Result->Get("PREF"), "f6=40000000") << "only the first '=' splits";
    EXPECT_EQ(Launches.load(), 1);
    EXPECT_EQ(Launched.load(), PlatformLoginMode::WebView);
    EXPECT_FALSE(Login.IsWaiting());
}

TEST(PlatformLogin, AddAccountOpensTheAddAccountPage) {
    PlatformLogin Login;
    std::atomic<PlatformLoginMode> Launched{PlatformLoginMode::WebView};
    Login.SetLauncher([&](const PlatformLoginMode Mode) {
        Launched = Mode;
        return true;
    });
    auto Pending = RunAsync(Login, {}, true);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    EXPECT_EQ(Login.GetWaitingMode(), PlatformLoginMode::AddAccount);
    Login.Cancel();
    EXPECT_EQ(Pending.get().error().Code, ErrorCode::Cancelled);
    EXPECT_EQ(Launched.load(), PlatformLoginMode::AddAccount);
}

TEST(PlatformLogin, AHeaderWithoutASessionKeepsWaiting) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return true; });
    auto Pending = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    // Consent and visitor cookies before the user signed in: not a session.
    const auto Early = Login.DeliverCookieHeader("YSC=abc; VISITOR_INFO1_LIVE=xyz; SOCS=CAI");
    ASSERT_FALSE(Early);
    EXPECT_EQ(Early.error().Code, ErrorCode::NotSignedIn);
    EXPECT_TRUE(Login.IsWaiting());
    ASSERT_TRUE(Login.DeliverCookieHeader(SessionHeader));
    EXPECT_TRUE(Pending.get());
}

TEST(PlatformLogin, DeliveriesOutsideARunAreRefused) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return true; });
    EXPECT_EQ(Login.DeliverCookieHeader(SessionHeader).error().Code, ErrorCode::InvalidState) << "the UI can't store a session on its own";
    auto Pending = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    ASSERT_TRUE(Login.DeliverCookieHeader(SessionHeader));
    ASSERT_TRUE(Pending.get());
    EXPECT_EQ(Login.DeliverCookieHeader(SessionHeader).error().Code, ErrorCode::InvalidState) << "a second, late delivery";
    Login.Cancel(); // nothing waits: harmless
    EXPECT_FALSE(Login.IsWaiting());
}

TEST(PlatformLogin, OnlyOneRunAtATime) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return true; });
    auto Pending = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    const auto Second = Login.Run(false, {}, 1s);
    ASSERT_FALSE(Second);
    EXPECT_EQ(Second.error().Code, ErrorCode::InvalidState);
    EXPECT_TRUE(Login.IsWaiting()) << "the first Run still waits";
    Login.Cancel();
    EXPECT_EQ(Pending.get().error().Code, ErrorCode::Cancelled);
}

TEST(PlatformLogin, StopTokenCancelsTheWaitAndClosesTheScreen) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return true; });
    std::atomic<int> Closes{0};
    Login.SetCloser([&] { ++Closes; });
    std::stop_source Source;
    auto Pending = RunAsync(Login, Source.get_token());
    ASSERT_TRUE(WaitUntilWaiting(Login));
    Source.request_stop();
    EXPECT_EQ(Pending.get().error().Code, ErrorCode::Cancelled);
    EXPECT_FALSE(Login.IsWaiting());
    EXPECT_EQ(Closes.load(), 1) << "sign-out while the screen is open closes it";

    // The user backing out closes the screen themselves: no second close.
    auto Again = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    Login.Cancel();
    EXPECT_EQ(Again.get().error().Code, ErrorCode::Cancelled);
    EXPECT_EQ(Closes.load(), 1);
}

TEST(PlatformLogin, TimesOutAndClosesTheScreen) {
    PlatformLogin Login;
    Login.SetLauncher([](PlatformLoginMode) { return true; });
    int Closes = 0;
    Login.SetCloser([&] { ++Closes; });
    const auto Result = Login.Run(false, {}, 30ms);
    ASSERT_FALSE(Result);
    EXPECT_EQ(Result.error().Code, ErrorCode::Timeout);
    EXPECT_FALSE(Login.IsWaiting());
    EXPECT_EQ(Closes, 1);
}

TEST(PlatformLogin, CookiesFileImportUsesTheDesktopParserOnce) {
    PlatformLogin Login;
    std::atomic<PlatformLoginMode> Launched{PlatformLoginMode::WebView};
    Login.SetLauncher([&](const PlatformLoginMode Mode) {
        Launched = Mode;
        return true;
    });
    Login.RequestCookiesFileNext();
    auto Pending = RunAsync(Login, {}, true); // add-account is ignored for a file import
    ASSERT_TRUE(WaitUntilWaiting(Login));
    EXPECT_EQ(Login.GetWaitingMode(), PlatformLoginMode::CookiesFile);

    // Not a cookies.txt with YouTube cookies: the Run keeps waiting for another pick.
    const auto Junk = Login.DeliverCookiesFile("<html>not a cookie file</html>", 1'800'000'000);
    ASSERT_FALSE(Junk);
    EXPECT_EQ(Junk.error().Code, ErrorCode::ParseError);
    const auto NoSession = Login.DeliverCookiesFile(".youtube.com\tTRUE\t/\tTRUE\t2000000000\tPREF\tf6=1\n", 1'800'000'000);
    ASSERT_FALSE(NoSession);
    EXPECT_EQ(NoSession.error().Code, ErrorCode::NotSignedIn);
    const std::string TooLarge(PlatformLogin::MaxCookiesFileBytes + 1, '#');
    EXPECT_EQ(Login.DeliverCookiesFile(TooLarge, 1'800'000'000).error().Code, ErrorCode::ParseError);
    EXPECT_TRUE(Login.IsWaiting());

    const std::string File =
        "# Netscape HTTP Cookie File\n"
        ".youtube.com\tTRUE\t/\tTRUE\t2000000000\tSAPISID\tsapi\n"
        "#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t2000000000\tSID\tsid\n"
        ".google.com\tTRUE\t/\tTRUE\t2000000000\tLSID\taccount-master\n";
    ASSERT_TRUE(Login.DeliverCookiesFile(File, 1'800'000'000));
    const auto Result = Pending.get();
    ASSERT_TRUE(Result) << Result.error().ToString();
    EXPECT_EQ(Result->Get("SAPISID"), "sapi");
    EXPECT_FALSE(Result->Get("LSID")) << "Google-account cookies never go to YouTube";
    EXPECT_EQ(Launched.load(), PlatformLoginMode::CookiesFile);

    // The request was consumed: the next Run is the WebView again.
    auto Next = RunAsync(Login);
    ASSERT_TRUE(WaitUntilWaiting(Login));
    EXPECT_EQ(Login.GetWaitingMode(), PlatformLoginMode::WebView);
    Login.Cancel();
    EXPECT_EQ(Next.get().error().Code, ErrorCode::Cancelled);
}

TEST(PlatformLogin, ParseCookieHeaderDropsBadPairs) {
    const CookieJar Jar = PlatformLogin::ParseCookieHeader(" A=1 ;B = two;noequals; =empty;C=x\ry;D\x01=z;E=;F=a=b;G H=1");
    EXPECT_EQ(Jar.Get("A"), "1");
    EXPECT_EQ(Jar.Get("B"), "two");
    EXPECT_FALSE(Jar.Get("noequals"));
    EXPECT_FALSE(Jar.Get("C")) << "control character in the value";
    EXPECT_FALSE(Jar.Get("D\x01"));
    EXPECT_EQ(Jar.Get("E"), "");
    EXPECT_EQ(Jar.Get("F"), "a=b");
    EXPECT_FALSE(Jar.Get("G H"));
    EXPECT_EQ(Jar.Size(), 4U);

    std::string Many;
    for (int I = 0; I < 300; ++I) {
        Many += "k" + std::to_string(I) + "=v;";
    }
    EXPECT_EQ(PlatformLogin::ParseCookieHeader(Many).Size(), 200U) << "at most 200 pairs";
    EXPECT_TRUE(PlatformLogin::ParseCookieHeader("").IsEmpty());
}

TEST(PlatformLogin, WipeProfileReportsTheWipersResult) {
    PlatformLogin Login;
    EXPECT_TRUE(Login.WipeProfile()) << "no WebView in this process: nothing to wipe";
    int Calls = 0;
    Login.SetProfileWiper([&] {
        ++Calls;
        return false;
    });
    const auto Failed = Login.WipeProfile();
    ASSERT_FALSE(Failed);
    EXPECT_EQ(Failed.error().Code, ErrorCode::IoError);
    Login.SetProfileWiper([&] {
        ++Calls;
        return true;
    });
    EXPECT_TRUE(Login.WipeProfile());
    EXPECT_EQ(Calls, 2);
}
