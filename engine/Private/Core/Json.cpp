#include "engine/Public/Core/Json.h"

#include <format>

namespace unsignedhx {

Result<nlohmann::json> ParseJson(const std::string_view Text, const JsonLimits& Limits) {
    if (Text.size() > Limits.MaxBytes) {
        return MakeError(ErrorCode::InvalidArgument, std::format("JSON input is {} bytes, limit is {}", Text.size(), Limits.MaxBytes));
    }

    // Linear nesting pre-scan: tracks depth outside string literals only.
    std::size_t Depth = 0;
    bool bInString = false;
    for (std::size_t Index = 0; Index < Text.size(); ++Index) {
        const char Character = Text[Index];
        if (bInString) {
            if (Character == '\\') {
                ++Index; // skip the escaped character
            } else if (Character == '"') {
                bInString = false;
            }
            continue;
        }
        switch (Character) {
            case '"':
                bInString = true;
                break;
            case '{':
            case '[':
                if (++Depth > Limits.MaxDepth) {
                    return MakeError(ErrorCode::InvalidArgument, std::format("JSON nesting exceeds {} levels", Limits.MaxDepth));
                }
                break;
            case '}':
            case ']':
                if (Depth > 0) {
                    --Depth;
                }
                break;
            default:
                break;
        }
    }

    nlohmann::json Document = nlohmann::json::parse(Text, nullptr, /*allow_exceptions*/ false);
    if (Document.is_discarded()) {
        return MakeError(ErrorCode::ParseError, "malformed JSON");
    }
    return Document;
}

} // namespace unsignedhx
