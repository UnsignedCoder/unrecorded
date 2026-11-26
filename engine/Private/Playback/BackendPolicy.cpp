#include "engine/Public/Playback/BackendPolicy.h"

namespace unsignedhx {

BackendDecision ChooseBackend(const BackendInputs& Inputs) {
    if (!Inputs.bSignedIn) {
        return {BackendChoice::Fallback, "signed out: YouTube's own player is used", false};
    }
    if (Inputs.bPremium.has_value() && !*Inputs.bPremium) {
        return {BackendChoice::Fallback, "free account: YouTube's own player is used, with its ads", false};
    }
    if (Inputs.CanaryError) {
        return {BackendChoice::Fallback, "native streaming is unavailable right now (" + Inputs.CanaryError->ToString() + ")", true};
    }
    return {BackendChoice::Native, Inputs.bPremium ? "Premium: native engine" : "Premium status unknown, canary healthy: native engine", false};
}

bool ShouldRetryOnFallback(const Error& NativeError) {
    switch (NativeError.Code) {
        case ErrorCode::NeedsFallback:
        case ErrorCode::BotCheck:
        case ErrorCode::Forbidden:
        case ErrorCode::Unplayable:
        case ErrorCode::DecodeError:
        case ErrorCode::HttpError:
        case ErrorCode::CryptoError:
            return true;
        default:
            return false;
    }
}

} // namespace unsignedhx
