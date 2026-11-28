#include "engine/Public/Connect/ConnectHandoff.h"

#include <algorithm>
#include <cmath>

namespace unsignedhx::ConnectHandoff {

CommitPlan PlanCommit(const std::int64_t ServerNowMs, const std::int64_t SenderPosMs, const bool bPlaying, const std::int64_t TargetLeadMs, const double RttMs,
                      const std::int64_t DurationMs) {
    const auto Rtt = static_cast<std::int64_t>(std::ceil(std::clamp(RttMs, 0.0, 2000.0)));
    const std::int64_t Lead = std::clamp(std::max(TargetLeadMs, MinLeadMs) + Rtt, MinLeadMs, MaxLeadMs);
    CommitPlan Out;
    Out.StartAtServerMs = ServerNowMs + Lead;
    Out.PosMs = std::max<std::int64_t>(0, SenderPosMs + (bPlaying ? Lead : 0));
    if (DurationMs > 0) {
        Out.PosMs = std::min(Out.PosMs, std::max<std::int64_t>(0, DurationMs - 1));
    }
    return Out;
}

StartPlan PlanStart(const std::int64_t StartAtServerMs, const std::int64_t CommitPosMs, const bool bPlaying, const std::int64_t ServerNowMs) {
    if (ServerNowMs < StartAtServerMs) {
        return {.WaitMs = static_cast<double>(StartAtServerMs - ServerNowMs), .PosMs = CommitPosMs};
    }
    return {.WaitMs = 0.0, .PosMs = CommitPosMs + (bPlaying ? ServerNowMs - StartAtServerMs : 0)};
}

float FadeGain(const double ElapsedMs, const std::int64_t FadeLengthMs) {
    if (FadeLengthMs <= 0 || ElapsedMs >= static_cast<double>(FadeLengthMs)) {
        return 0.0f;
    }
    if (ElapsedMs <= 0.0) {
        return 1.0f;
    }
    constexpr double HalfPi = 1.57079632679489661923;
    return static_cast<float>(std::cos(ElapsedMs / static_cast<double>(FadeLengthMs) * HalfPi));
}

} // namespace unsignedhx::ConnectHandoff
