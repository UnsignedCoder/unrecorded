#include <gtest/gtest.h>

#include "engine/Public/Core/Result.h"

using namespace unsignedhx;

namespace {
    Result<int> ParsePositive(const int Value) {
        if (Value <= 0) {
            return MakeError(ErrorCode::InvalidArgument, "must be positive");
        }
        return Value;
    }
} // namespace

TEST(Result, ValueAndErrorBranches) {
    const Result<int> Ok = ParsePositive(5);
    ASSERT_TRUE(Ok.has_value());
    EXPECT_EQ(*Ok, 5);

    const Result<int> Bad = ParsePositive(-1);
    ASSERT_FALSE(Bad.has_value());
    EXPECT_EQ(Bad.error().Code, ErrorCode::InvalidArgument);
    EXPECT_EQ(Bad.error().ToString(), "InvalidArgument: must be positive");
}

TEST(Result, HttpStatusIsIncludedInText) {
    const Error Err{ErrorCode::Forbidden, "bot check", 403};
    EXPECT_EQ(Err.ToString(), "Forbidden (HTTP 403): bot check");
}

TEST(Result, EveryCodeHasAName) {
    for (int Code = 0; Code <= static_cast<int>(ErrorCode::WebViewOutdated); ++Code) {
        EXPECT_NE(ErrorCodeToString(static_cast<ErrorCode>(Code)), "") << Code;
    }
}
