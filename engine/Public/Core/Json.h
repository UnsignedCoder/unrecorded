#pragma once
#include <cstddef>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Limits applied before untrusted JSON reaches nlohmann::json.
     *
     * nlohmann parses deep documents iteratively, but copying, comparing and dump()ing
     * them recurses. A document nested ~10,000 levels deep overflows the stack on copy
     * or dump (reproduced in the M0 security pass, see docs/SECURITY.md). Real YouTube
     * Music responses nest well under 100 levels, so MaxDepth leaves wide headroom.
     */
    struct JsonLimits {
        /** Maximum nesting of objects and arrays. */
        std::size_t MaxDepth = 256;
        /** Maximum input size in bytes. */
        std::size_t MaxBytes = 64ull * 1024 * 1024;
    };

    /**
     * @brief Parses JSON from an untrusted source (files, network) safely.
     *
     * Rejects oversize input and over-deep nesting with a linear pre-scan (no recursion),
     * then parses with exceptions disabled. The only entry point engine code should use
     * for JSON that didn't come from a string literal.
     *
     * @param Text Raw JSON text.
     * @param Limits Size and depth caps.
     * @return The document, or ParseError (malformed) / InvalidArgument (limits exceeded).
     */
    Result<nlohmann::json> ParseJson(std::string_view Text, const JsonLimits& Limits = {});
} // namespace unsignedhx
