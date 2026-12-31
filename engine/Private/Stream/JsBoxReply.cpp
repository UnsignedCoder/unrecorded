#include "engine/Private/Stream/JsBoxReply.h"

#include "engine/Public/Core/Json.h"

namespace unsignedhx::JsBoxReply {

Parsed Parse(const std::string& Line) {
    Parsed Out;
    Result<nlohmann::json> Json = ParseJson(Line, JsonLimits{.MaxDepth = 4, .MaxBytes = 16 * 1024 * 1024});
    if (!Json || !Json->is_object()) {
        Out.Error = "malformed reply";
        return Out;
    }
    const auto Ok = Json->find("ok");
    Out.bOk = Ok != Json->end() && Ok->is_boolean() && Ok->get<bool>();
    if (const auto Result = Json->find("result"); Result != Json->end()) {
        if (Result->is_string()) {
            Out.Value = Result->get<std::string>(); // a prepared player is megabytes: kept once, in Value
        } else {
            Out.Result = *Result;
        }
    }
    if (const auto Error = Json->find("error"); Error != Json->end() && Error->is_string()) {
        Out.Error = Error->get<std::string>().substr(0, 500);
    } else if (!Out.bOk) {
        Out.Error = "?";
    }
    return Out;
}

} // namespace unsignedhx::JsBoxReply
