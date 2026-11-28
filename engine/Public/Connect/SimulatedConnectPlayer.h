#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Connect/ConnectTypes.h"

namespace unsignedhx {
    /**
     * @brief A silent IConnectPlayer for tests and `ytm-cli connect-client` (no audio, no account).
     *
     * Keeps a queue and a position clock on the steady clock. A load takes LoadDelayMs before the
     * track counts as loaded (like resolving a stream), so the transfer's pre-resolve step is real.
     * Records the moment it started playing after a handoff and the fade gains it was given, so
     * tests can measure the gap and the overlap.
     *
     * @note Thread-safe (one mutex).
     */
    class SimulatedConnectPlayer final : public IConnectPlayer {
    public:
        /** @param InLoadDelayMs How long a load takes. */
        explicit SimulatedConnectPlayer(double InLoadDelayMs = 150.0) : LoadDelayMs(InLoadDelayMs) {}

        ConnectLocalState GetLocalState() const override;
        std::vector<ConnectQueueEntry> GetQueueFromCurrent(std::size_t Max, int& OutCurrentIndex, int& OutTotal) const override;
        ConnectQueueContext GetContext() const override;
        void Play() override;
        void Pause() override;
        void Seek(std::int64_t PositionMs) override;
        void Next() override;
        void Previous() override;
        void SetShuffle(bool bEnabled) override;
        void SetRepeat(ConnectRepeat Mode) override;
        void QueueAdd(const std::vector<JamTrack>& Tracks, bool bNext) override;
        bool QueueRemove(const std::string& ItemId) override;
        bool QueueMove(const std::string& ItemId, int ToIndex) override;
        bool QueueJump(const std::string& ItemId) override;
        void PlayTracks(const std::vector<JamTrack>& Tracks, int Index, const ConnectQueueContext& Context) override;
        void PrepareTransfer(const std::vector<JamTrack>& Items, std::int64_t PositionMs, bool bShuffle, ConnectRepeat Repeat,
                             const ConnectQueueContext& Context) override;
        void SetFadeGain(float Gain) override;
        void StopAfterHandoff() override;
        void RequestVolume(int Volume, std::optional<bool> bMuted) override;
        void OnRemoteAuthority(bool bRemotePlays) override;

        // --- Test inspection ---
        /** @brief Steady ms of the last Play() that started audio (0 if never). */
        double GetLastStartLocalMs() const;
        /** @brief Steady ms of the moment the fade gain first dropped below 1 (0 if never). */
        double GetFadeStartLocalMs() const;
        /** @brief Steady ms it stopped after a handoff (0 if never). */
        double GetStoppedLocalMs() const;
        /** @brief The last volume a remote asked for (-1 if none). */
        int GetRequestedVolume() const;
        /** @brief The last OnRemoteAuthority value. */
        bool IsRemoteAuthority() const;
        /** @brief Current gain. */
        float GetFadeGain() const;

    private:
        /** One queue item. */
        struct Item {
            std::uint64_t Id = 0;
            JamTrack Track;
        };

        /** Position now (caller holds Mutex). */
        std::int64_t PositionLocked(double NowMs) const;
        /** Finishes a load whose time has come (caller holds Mutex). */
        void SettleLocked(double NowMs) const;
        /** Starts loading Index at Pos (caller holds Mutex). */
        void LoadLocked(std::size_t Index, std::int64_t Pos, bool bPlayAfter);

        /** Load latency. */
        double LoadDelayMs;
        /** Guards everything below. */
        mutable std::mutex Mutex;
        std::vector<Item> Queue;
        std::size_t Current = 0;
        std::uint64_t NextId = 1;
        std::uint64_t Revision = 1;
        ConnectQueueContext Context;
        bool bShuffle = false;
        ConnectRepeat Repeat = ConnectRepeat::Off;
        /** Loaded, and whether it plays. */
        mutable bool bLoaded = false;
        mutable bool bPlaying = false;
        /** Loading finishes at this steady ms (0 = not loading). */
        mutable double LoadDoneAtMs = 0.0;
        /** Play when the load finishes. */
        mutable bool bPlayAfterLoad = false;
        /** Position at AnchorMs. */
        mutable std::int64_t AnchorPos = 0;
        mutable double AnchorMs = 0.0;
        float Gain = 1.0f;
        mutable double LastStartMs = 0.0;
        double FadeStartMs = 0.0;
        double StoppedMs = 0.0;
        int RequestedVolume = -1;
        bool bRemoteAuthority = false;
    };
} // namespace unsignedhx
