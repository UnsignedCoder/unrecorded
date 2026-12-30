#include "engine/Public/Core/Result.h"

#include <format>

namespace unsignedhx {

std::string_view ErrorCodeToString(const ErrorCode Code) {
    switch (Code) {
        case ErrorCode::None:               return "None";
        case ErrorCode::Unknown:            return "Unknown";
        case ErrorCode::InvalidArgument:    return "InvalidArgument";
        case ErrorCode::InvalidState:       return "InvalidState";
        case ErrorCode::NotFound:           return "NotFound";
        case ErrorCode::IoError:            return "IoError";
        case ErrorCode::ParseError:         return "ParseError";
        case ErrorCode::SchemaViolation:    return "SchemaViolation";
        case ErrorCode::Cancelled:          return "Cancelled";
        case ErrorCode::Timeout:            return "Timeout";
        case ErrorCode::NetworkUnavailable: return "NetworkUnavailable";
        case ErrorCode::HttpError:          return "HttpError";
        case ErrorCode::RateLimited:        return "RateLimited";
        case ErrorCode::NotSignedIn:        return "NotSignedIn";
        case ErrorCode::AuthExpired:        return "AuthExpired";
        case ErrorCode::Forbidden:          return "Forbidden";
        case ErrorCode::BotCheck:           return "BotCheck";
        case ErrorCode::Unplayable:         return "Unplayable";
        case ErrorCode::RegionRestricted:   return "RegionRestricted";
        case ErrorCode::NeedsFallback:      return "NeedsFallback";
        case ErrorCode::DecodeError:        return "DecodeError";
        case ErrorCode::DeviceError:        return "DeviceError";
        case ErrorCode::CryptoError:        return "CryptoError";
        case ErrorCode::WebViewOutdated:    return "WebViewOutdated";
        case ErrorCode::KeyLost:            return "KeyLost";
    }
    return "Unknown";
}

std::string Error::ToString() const {
    if (HttpStatus != 0) {
        return std::format("{} (HTTP {}): {}", ErrorCodeToString(Code), HttpStatus, Message);
    }
    return std::format("{}: {}", ErrorCodeToString(Code), Message);
}

} // namespace unsignedhx
