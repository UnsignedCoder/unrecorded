#include "engine/Public/Jam/DriftController.h"

#include <algorithm>
#include <cmath>

namespace unsignedhx {

DriftController::DriftController(const DriftConfig InConfig) : Config(InConfig) {
    Config.Window = std::clamp<std::size_t>(Config.Window, 1, Recent.size());
}

void DriftController::Reset() {
    Count = 0;
    Next = 0;
    if (State != DriftState::Seeking) {
        State = DriftState::InSync;
    }
}

double DriftController::Median() const {
    std::array<double, 16> Sorted{};
    std::copy_n(Recent.begin(), Count, Sorted.begin());
    std::sort(Sorted.begin(), Sorted.begin() + static_cast<std::ptrdiff_t>(Count));
    if (Count % 2 == 1) {
        return Sorted[Count / 2];
    }
    return (Sorted[Count / 2 - 1] + Sorted[Count / 2]) / 2.0;
}

DriftDecision DriftController::Update(const double DriftMs, const double ExpectedMs, const double NowLocalMs, const double CurrentRate) {
    DriftDecision Out;
    if (State == DriftState::Seeking) {
        if (NowLocalMs - SeekAtLocalMs < Config.SettleMs) {
            Out.State = State;
            Out.SmoothedDriftMs = DriftMs;
            return Out;
        }
        State = DriftState::InSync;
        Count = 0;
        Next = 0;
        if (bLearnLead && std::abs(DriftMs) < Config.HardSeekMs) {
            // Behind after the seek (negative drift) means the seek took that long: aim further ahead.
            SeekLeadMs = std::clamp(SeekLeadMs - DriftMs * 0.5, 0.0, 1000.0);
        }
        bLearnLead = false;
    }

    Recent[Next] = DriftMs;
    Next = (Next + 1) % Config.Window;
    Count = std::min(Count + 1, Config.Window);
    const double Smoothed = Median();
    const double Magnitude = std::abs(Smoothed);
    Out.SmoothedDriftMs = Smoothed;

    // A large drift seeks as soon as two samples agree (a single sample might be one stale pulse).
    if (Magnitude > Config.HardSeekMs && Count >= std::min<std::size_t>(2, Config.Window)) {
        State = DriftState::Seeking;
        SeekAtLocalMs = NowLocalMs;
        bLearnLead = true;
        Out.Action = DriftDecision::Kind::Seek;
        Out.SeekToMs = static_cast<std::int64_t>(std::llround(std::max(0.0, ExpectedMs + SeekLeadMs)));
        Out.State = State;
        Out.Rate = 1.0;
        return Out;
    }

    if (Config.bHardSeekOnly) {
        State = DriftState::InSync;
        Out.State = State;
        if (std::abs(CurrentRate - 1.0) > 1e-9) {
            Out.Action = DriftDecision::Kind::SetRate;
            Out.Rate = 1.0;
        }
        return Out;
    }

    if (State == DriftState::InSync && Magnitude > Config.DeadbandMs) {
        State = DriftState::Correcting;
    } else if (State == DriftState::Correcting && Magnitude < Config.ExitMs) {
        State = DriftState::InSync;
    }

    double Rate = 1.0;
    if (State == DriftState::Correcting) {
        // Positive drift (ahead) slows down; negative speeds up.
        Rate = 1.0 - std::clamp(Smoothed / (Config.ConvergeSeconds * 1000.0), -Config.MaxRateDelta, Config.MaxRateDelta);
    }
    Out.State = State;
    Out.Rate = Rate;
    if (std::abs(Rate - CurrentRate) > 0.0005) {
        Out.Action = DriftDecision::Kind::SetRate;
    }
    return Out;
}

} // namespace unsignedhx
