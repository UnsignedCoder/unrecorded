#include "engine/Public/Core/SchemaValidator.h"

#include <format>

#include <valijson/adapters/nlohmann_json_adapter.hpp>
#include <valijson/schema.hpp>
#include <valijson/schema_parser.hpp>
#include <valijson/validation_results.hpp>
#include <valijson/validator.hpp>

namespace unsignedhx {

struct SchemaValidator::Impl {
    valijson::Schema Schema;
};

SchemaValidator::SchemaValidator() : Pimpl(std::make_unique<Impl>()) {}
SchemaValidator::SchemaValidator(SchemaValidator&&) noexcept = default;
SchemaValidator& SchemaValidator::operator=(SchemaValidator&&) noexcept = default;
SchemaValidator::~SchemaValidator() = default;

Result<SchemaValidator> SchemaValidator::Create(const nlohmann::json& SchemaDocument) {
    SchemaValidator Validator;
    try {
        valijson::SchemaParser Parser;
        const valijson::adapters::NlohmannJsonAdapter Adapter(SchemaDocument);
        Parser.populateSchema(Adapter, Validator.Pimpl->Schema);
    } catch (const std::exception& Exception) {
        // valijson reports malformed schemas by throwing; keep that inside this boundary.
        return MakeError(ErrorCode::SchemaViolation, std::format("invalid schema: {}", Exception.what()));
    }
    return Validator;
}

Result<void> SchemaValidator::Validate(const nlohmann::json& Document) const {
    valijson::Validator Validator;
    valijson::ValidationResults Results;
    const valijson::adapters::NlohmannJsonAdapter Adapter(Document);
    try {
        if (Validator.validate(Pimpl->Schema, Adapter, &Results)) {
            return {};
        }
    } catch (const std::exception& Exception) {
        // valijson can throw mid-validation (e.g. std::regex complexity errors on `pattern`).
        // Keep it inside this boundary: an unvalidatable document is a rejected document.
        return MakeError(ErrorCode::SchemaViolation, std::format("validation aborted: {}", Exception.what()));
    }

    std::string Message;
    valijson::ValidationResults::Error Error;
    int Count = 0;
    while (Results.popError(Error)) {
        if (++Count > 20) {
            Message += "; ...";
            break;
        }
        std::string Path;
        for (const std::string& Segment : Error.context) {
            Path += Segment;
        }
        if (!Message.empty()) {
            Message += "; ";
        }
        Message += std::format("{}: {}", Path, Error.description);
    }
    return MakeError(ErrorCode::SchemaViolation, Message);
}

} // namespace unsignedhx
