#include "engine/Public/Playback/TrackTransition.h"

namespace unsignedhx {

const char* TransitionPlanName(const TransitionPlan Plan) {
    switch (Plan) {
        case TransitionPlan::Disabled:        return "disabled";
        case TransitionPlan::JamActive:       return "jam";
        case TransitionPlan::NotNative:       return "not-native";
        case TransitionPlan::NothingNext:     return "nothing-next";
        case TransitionPlan::NextNotNative:   return "next-not-native";
        case TransitionPlan::UnknownDuration: return "unknown-duration";
        case TransitionPlan::TooEarly:        return "too-early";
        case TransitionPlan::Preload:         return "preload";
    }
    return "unknown";
}

TransitionPlan PlanTransition(const TransitionInputs& In) {
    if (!In.bGapless && In.Crossfade <= std::chrono::milliseconds{0}) {
        return TransitionPlan::Disabled;
    }
    if (!In.bAutoAdvance) {
        return TransitionPlan::JamActive;
    }
    if (!In.bActiveSupportsTransitions) {
        return TransitionPlan::NotNative;
    }
    if (!In.bHasNext) {
        return TransitionPlan::NothingNext;
    }
    // A cached track always plays natively; an uncached one streams natively only when online
    // with the native backend chosen (otherwise it would play on the fallback, or be skipped).
    if (!In.bNextCached && (!In.bOnline || !In.bNativeChoice)) {
        return TransitionPlan::NextNotNative;
    }
    if (In.Duration <= std::chrono::milliseconds{0}) {
        return TransitionPlan::UnknownDuration;
    }
    const std::chrono::milliseconds Left = In.Duration - In.Position;
    return Left > PreloadLead(In.Crossfade) ? TransitionPlan::TooEarly : TransitionPlan::Preload;
}

} // namespace unsignedhx
