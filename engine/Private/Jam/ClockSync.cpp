#include "engine/Public/Jam/ClockSync.h"

#include <algorithm>
#include <cmath>

namespace unsignedhx {

bool ClockSync::AddSample(const double T0LocalMs, const double T1LocalMs, const double ServerTimeMs) {
    const double Rtt = T1LocalMs - T0LocalMs;
    if (!(Rtt >= 0.0) || Rtt > MaxRttMs) {
        return false;
    }
    Samples.push_back({.OffsetMs = ServerTimeMs - (T1LocalMs - Rtt / 2.0), .RttMs = Rtt});
    while (Samples.size() > WindowSize) {
        Samples.pop_front();
    }
    const auto Best = std::min_element(Samples.begin(), Samples.end(), [](const Sample& A, const Sample& B) { return A.RttMs < B.RttMs; });
    Target = Best->OffsetMs;
    BestRtt = Best->RttMs;
    if (!bHasApplied) {
        Applied = Target;
        bHasApplied = true;
        bSlewing = false;
        LastSlewLocalMs = T1LocalMs;
        return true;
    }
    if (std::abs(Target - Applied) <= SlewThresholdMs && !bSlewing) {
        Applied = Target;
    } else {
        // Advance any slew in progress to now before changing course.
        OffsetAt(T1LocalMs);
        bSlewing = std::abs(Target - Applied) > 0.0;
    }
    return true;
}

double ClockSync::OffsetAt(const double LocalMs) {
    if (bSlewing) {
        const double Elapsed = std::max(0.0, LocalMs - LastSlewLocalMs);
        const double Step = Elapsed * SlewRate;
        const double Diff = Target - Applied;
        if (std::abs(Diff) <= Step) {
            Applied = Target;
            bSlewing = false;
        } else {
            Applied += Diff > 0 ? Step : -Step;
        }
    }
    LastSlewLocalMs = std::max(LastSlewLocalMs, LocalMs);
    return Applied;
}

void ClockSync::Reset() {
    Samples.clear();
    Applied = Target = BestRtt = LastSlewLocalMs = 0.0;
    bSlewing = bHasApplied = false;
}

} // namespace unsignedhx
