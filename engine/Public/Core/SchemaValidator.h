#pragma once
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Validates JSON documents against a JSON Schema (draft 4/7) using valijson.
     *
     * Guards every JSON boundary the engine owns: `metadata.json` written by the sync
     * service, theme files, Jam protocol messages. Stale or malformed data from an
     * older build, a hand edit or a hostile peer is rejected before it reaches the
     * code that assumes its shape.
     *
     * @note Only use schemas we ship. valijson compiles `pattern` keywords with
     *       std::regex, so an attacker-supplied schema could cause catastrophic
     *       backtracking (ReDoS). See docs/DEPENDENCIES.md.
     * @see docs/engine/LIBRARY_AND_SEARCH.md (metadata.json schema)
     */
    class SchemaValidator {
    public:
        /**
         * @brief Compiles a schema once, for reuse across many Validate() calls.
         * @param SchemaDocument The JSON Schema itself.
         * @return The validator, or SchemaViolation if the schema is malformed.
         */
        static Result<SchemaValidator> Create(const nlohmann::json& SchemaDocument);

        SchemaValidator(SchemaValidator&&) noexcept;
        SchemaValidator& operator=(SchemaValidator&&) noexcept;
        ~SchemaValidator();

        /**
         * @brief Checks Document against the compiled schema.
         * @return Empty on success. Otherwise SchemaViolation, with every failing JSON
         *         path and reason joined in the message (capped at the first 20).
         */
        Result<void> Validate(const nlohmann::json& Document) const;

    private:
        SchemaValidator();

        /** valijson types are hidden behind PIMPL so its headers don't leak into every includer. */
        struct Impl;
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
