#include <gtest/gtest.h>

#include <string>

#include "engine/Public/Core/Json.h"

using namespace unsignedhx;

TEST(ParseJson, ParsesValidDocuments) {
    const auto Doc = ParseJson(R"({"a":[1,2,{"b":"c"}],"s":"[{not nesting}]"})");
    ASSERT_TRUE(Doc) << Doc.error().ToString();
    EXPECT_EQ((*Doc)["a"][2]["b"], "c");
}

TEST(ParseJson, MalformedIsParseErrorNotException) {
    const auto Doc = ParseJson("{ nope");
    ASSERT_FALSE(Doc);
    EXPECT_EQ(Doc.error().Code, ErrorCode::ParseError);
}

// Regression (M0 security pass): nlohmann copies/dumps recurse, and a 10,000-deep document
// overflowed the stack. Over-deep input must be rejected before it is ever parsed.
TEST(ParseJson, RejectsOverDeepNestingBeforeParsing) {
    const std::string Deep = std::string(100000, '[') + std::string(100000, ']');
    const auto Doc = ParseJson(Deep);
    ASSERT_FALSE(Doc);
    EXPECT_EQ(Doc.error().Code, ErrorCode::InvalidArgument);

    const std::string Ok = std::string(200, '[') + std::string(200, ']');
    EXPECT_TRUE(ParseJson(Ok));
}

TEST(ParseJson, BracketsInsideStringsDontCountAsNesting) {
    const std::string Text = "{\"s\":\"" + std::string(5000, '[') + "\\\"" + "\"}";
    EXPECT_TRUE(ParseJson(Text));
}

TEST(ParseJson, RejectsOversizeInput) {
    const auto Doc = ParseJson(std::string(2048, ' '), JsonLimits{.MaxDepth = 8, .MaxBytes = 1024});
    ASSERT_FALSE(Doc);
    EXPECT_EQ(Doc.error().Code, ErrorCode::InvalidArgument);
}
