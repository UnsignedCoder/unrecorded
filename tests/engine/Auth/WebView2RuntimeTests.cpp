#include <gtest/gtest.h>

#include <string>

#include "engine/Public/Auth/WebView2Runtime.h"

using namespace unsignedhx;
using namespace unsignedhx::WebView2Runtime;

TEST(WebView2Runtime, ParsesFourPartVersionsAndChannelSuffixes) {
    EXPECT_EQ(ParseVersion(L"157.0.4341.46"), (Version{157, 0, 4341, 46}));
    EXPECT_EQ(ParseVersion(L"158.0.4400.1 beta"), (Version{158, 0, 4400, 1}));
    EXPECT_EQ(ParseVersion(L"4294967295.0.0.0"), (Version{4294967295u, 0, 0, 0}));
    for (const wchar_t* Bad : {L"", L"157", L"157.0.4341", L"157.0.4341.46.1", L"157..4341.46", L".0.4341.46", L"157.0.4341.", L"157.0.4341.46a",
                               L"-157.0.4341.46", L"157.0.4341.4 6", L"157.0.4341.46 ", L"157.0.4341.46 beta!",L"4294967296.0.0.0", L"00000000001.0.0.0", L"\x0661\x0665\x0667.0.0.0"}) {
        EXPECT_FALSE(ParseVersion(Bad)) << std::wstring(Bad).size();
    }
}

TEST(WebView2Runtime, ComparesNumericallyNotLexically) {
    EXPECT_EQ(CompareVersions(L"157.0.4341.46", L"157.0.4341.46"), 0);
    EXPECT_EQ(CompareVersions(L"157.0.4341.46 dev", L"157.0.4341.46"), 0);
    EXPECT_EQ(CompareVersions(L"157.0.4341.9", L"157.0.4341.46"), -1); // "9" > "46" as text
    EXPECT_EQ(CompareVersions(L"157.0.10000.0", L"157.0.4341.46"), 1);
    EXPECT_EQ(CompareVersions(L"99.9.9999.999", L"157.0.0.0"), -1);
    EXPECT_EQ(CompareVersions(L"158.0.0.0", L"157.9.9999.999"), 1);
    EXPECT_FALSE(CompareVersions(L"garbage", L"157.0.4341.46"));
    EXPECT_FALSE(CompareVersions(L"157.0.4341.46", L""));
}

TEST(WebView2Runtime, MinimumIsCve2026_125350FixAndFailsClosed) {
    EXPECT_EQ(MinimumVersion, L"157.0.4341.46");
    EXPECT_TRUE(IsSupportedVersion(L"157.0.4341.46"));
    EXPECT_TRUE(IsSupportedVersion(L"157.0.4341.47"));
    EXPECT_TRUE(IsSupportedVersion(L"160.0.1.0 canary"));
    EXPECT_FALSE(IsSupportedVersion(L"157.0.4341.45"));
    EXPECT_FALSE(IsSupportedVersion(L"157.0.4341.42")); // the Edge build before the fix
    EXPECT_FALSE(IsSupportedVersion(L"149.0.4022.80"));
    EXPECT_FALSE(IsSupportedVersion(L""));
    EXPECT_FALSE(IsSupportedVersion(L"not a version"));
}

#ifdef _WIN32
// Whatever runtime this machine has, the gate and the pure check must agree.
TEST(WebView2Runtime, CheckInstalledAgreesWithThePureCheck) {
    const Result<std::string> Installed = CheckInstalled();
    if (Installed) {
        EXPECT_TRUE(IsSupportedVersion(std::wstring(Installed->begin(), Installed->end())));
    } else {
        EXPECT_EQ(Installed.error().Code, ErrorCode::WebViewOutdated);
        EXPECT_NE(Installed.error().Message.find("157.0.4341.46"), std::string::npos);
    }
}
#endif
