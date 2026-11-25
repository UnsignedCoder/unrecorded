#include <gtest/gtest.h>

#include "engine/Public/Core/SchemaValidator.h"

using namespace unsignedhx;
using nlohmann::json;

namespace {
    // A cut-down canonical track schema (doc section 3.6).
    const json TrackSchema = json::parse(R"({
        "$schema": "http://json-schema.org/draft-07/schema#",
        "type": "object",
        "required": ["video_id", "title", "artists", "duration_seconds"],
        "properties": {
            "video_id": {"type": "string", "minLength": 11, "maxLength": 11},
            "title": {"type": "string"},
            "artists": {"type": "array", "items": {"type": "object", "required": ["name"]}},
            "duration_seconds": {"type": "integer", "minimum": 0},
            "explicit": {"type": "boolean"}
        }
    })");
} // namespace

TEST(SchemaValidator, AcceptsValidTrack) {
    auto Validator = SchemaValidator::Create(TrackSchema);
    ASSERT_TRUE(Validator) << Validator.error().ToString();
    const json Track = {{"video_id", "dQw4w9WgXcQ"}, {"title", "Song"}, {"artists", {{{"name", "Artist"}}}},
                        {"duration_seconds", 213}, {"explicit", false}};
    EXPECT_TRUE(Validator->Validate(Track));
}

TEST(SchemaValidator, ReportsEveryViolationWithPath) {
    auto Validator = SchemaValidator::Create(TrackSchema);
    ASSERT_TRUE(Validator);
    const json Bad = {{"video_id", "short"}, {"artists", {{{"id", "x"}}}}, {"duration_seconds", -5}};
    const auto Result = Validator->Validate(Bad);
    ASSERT_FALSE(Result);
    EXPECT_EQ(Result.error().Code, ErrorCode::SchemaViolation);
    const std::string& Message = Result.error().Message;
    EXPECT_NE(Message.find("title"), std::string::npos) << Message;
    EXPECT_NE(Message.find("video_id"), std::string::npos) << Message;
    EXPECT_NE(Message.find("duration_seconds"), std::string::npos) << Message;
}

TEST(SchemaValidator, MalformedSchemaIsAnErrorNotACrash) {
    const auto Validator = SchemaValidator::Create(json::parse(R"({"type": 12345})"));
    ASSERT_FALSE(Validator);
    EXPECT_EQ(Validator.error().Code, ErrorCode::SchemaViolation);
}
