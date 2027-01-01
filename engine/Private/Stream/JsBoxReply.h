#pragma once
// One reply line from the jsbox (jsbox/JsBoxLoop.h), parsed like hostile input: once player code
// has run in the box it can write anything on its end. Shared by the Windows and Android
// JsSandbox halves (ADR-0255).

#include <string>

#include <nlohmann/json.hpp>

namespace unsignedhx::JsBoxReply {

    /** @brief A type-checked reply. */
    struct Parsed {
        /** "ok" was the boolean true. */
        bool bOk = false;
        /** "result" when it is a string. */
        std::string Value;
        /** "result" when it is not a string (the inspect op answers with an object); null otherwise. */
        nlohmann::json Result;
        /** "error" (at most 500 bytes), "?" when a failure carried none, or why the line was refused. */
        std::string Error;
    };

    /** @brief Parses one line (depth and size bounded). Never throws. */
    Parsed Parse(const std::string& Line);

} // namespace unsignedhx::JsBoxReply
