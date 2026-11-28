#pragma once
#include <functional>
#include <mutex>
#include <optional>

#include "engine/Public/Connect/ConnectTypes.h"
#include "engine/Public/Queue/QueueModel.h"

namespace unsignedhx {
    class PlaybackController;

    /**
     * @brief IConnectPlayer over the engine's PlaybackController and QueueModel (the app's player).
     *
     * Unlike the Jam player it doesn't take the queue over: Connect moves the user's own playback
     * between their devices, so the local queue, shuffle and repeat stay theirs. A transfer replaces
     * the queue with what the sender was playing and loads it paused (the stream is resolved with
     * THIS device's YouTube Music session) before the start time. Volume belongs to the app
     * (PlayerBridge): remote requests go out through OnVolumeRequested.
     *
     * @note Thread-safe: every call queues a controller command or takes the queue's own lock.
     */
    class EngineConnectPlayer final : public IConnectPlayer {
    public:
        /**
         * @param InController The engine's controller (must outlive this).
         * @param InQueue The engine's queue.
         */
        EngineConnectPlayer(PlaybackController& InController, QueueModel& InQueue);

        /** @brief Where remote volume requests go (Engine publishes Events::ConnectVolumeRequested). */
        void SetVolumeHandler(std::function<void(int, std::optional<bool>)> Handler);
        /**
         * @brief Called when another device starts or stops being the one that plays while this one
         *        doesn't (Engine: drops the restored resume cue and publishes the change).
         */
        void SetRemoteAuthorityHandler(std::function<void(bool)> Handler);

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

    private:
        /** Index of the item with this id, or nullopt. */
        std::optional<std::size_t> IndexOf(const std::string& ItemId) const;

        /** The controller. */
        PlaybackController& Controller;
        /** The queue. */
        QueueModel& Queue;
        /** Guards the handlers. */
        mutable std::mutex Mutex;
        /** Remote volume requests. */
        std::function<void(int, std::optional<bool>)> VolumeHandler;
        /** Remote authority changes. */
        std::function<void(bool)> RemoteHandler;
    };

    /** @brief The engine queue's context on the Connect wire, and back. */
    ConnectQueueContext ToConnectContext(const QueueContext& Context);
    QueueContext FromConnectContext(const ConnectQueueContext& Context);
} // namespace unsignedhx
