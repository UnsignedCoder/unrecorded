#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Jam/JamTypes.h"

namespace unsignedhx {
    /** @brief What kind of device a Connect device says it is (connect_e2e DeviceType). */
    enum class ConnectDeviceType : std::uint8_t { Desktop, Laptop, Phone, Tablet, Web };

    /** @brief Repeat mode on the wire (connect_e2e RepeatMode). */
    enum class ConnectRepeat : std::uint8_t { Off, All, One };

    /** @brief A device's playback state on the wire. */
    enum class ConnectPlayState : std::uint8_t { Idle, Loading, Playing, Paused };

    /** @brief Wire names. */
    std::string_view ToWire(ConnectDeviceType Type);
    std::string_view ToWire(ConnectRepeat Repeat);
    std::string_view ToWire(ConnectPlayState State);
    /** @brief Parses a wire name (input already schema-validated; unknown falls back to the first value). */
    ConnectDeviceType DeviceTypeFromWire(std::string_view Text);
    ConnectRepeat RepeatFromWire(std::string_view Text);
    ConnectPlayState PlayStateFromWire(std::string_view Text);

    /** @brief Where a queue came from (public ids only), so a device that takes over can continue it. */
    struct ConnectQueueContext {
        /** "none", "playlist", "album", "artist", "radio", "search", "single". */
        std::string Kind = "none";
        /** Playlist/album/channel id. */
        std::string Id;
        /** Display title. */
        std::string Title;
        /** Watch playlist for autoplay continuation. */
        std::string Radio;
    };

    /**
     * @brief What a device broadcasts about itself (connect_e2e `presence`), every 5 s and on change.
     * Everything in it is a claim by another of the user's own devices, shown as plain text.
     */
    struct ConnectPresence {
        /** Device name (1 to 64 characters). */
        std::string Name;
        /** Device kind. */
        ConnectDeviceType Type = ConnectDeviceType::Desktop;
        /** Can play audio (the phone remote can't). */
        bool bCanPlay = true;
        /** Claims to be the device that plays (the authority). */
        bool bActive = false;
        /** Authority epoch of that claim. */
        std::uint64_t Epoch = 0;
        /** Playback state. */
        ConnectPlayState State = ConnectPlayState::Idle;
        /** Now playing, if anything. */
        std::optional<JamTrack> Now;
        /** Position at AtServerMs. */
        std::int64_t PosMs = 0;
        /** Server time the position was read. */
        std::int64_t AtServerMs = 0;
        /** Length of the track. */
        std::int64_t DurationMs = 0;
        /** Volume 0..100. */
        int Volume = 100;
        /** Muted. */
        bool bMuted = false;
        /** Shuffle on. */
        bool bShuffle = false;
        /** Repeat. */
        ConnectRepeat Repeat = ConnectRepeat::Off;
        /** Items in the queue. */
        int QueueLen = 0;
    };

    /** @brief One entry of a playing device's queue (connect_e2e QueueEntry). */
    struct ConnectQueueEntry {
        /** The playing device's own queue item id (decimal). */
        std::string Id;
        /** The track. */
        JamTrack Track;
    };

    /** @brief A remote-control action (connect_e2e `command`). */
    struct ConnectCommand {
        /** "play", "pause", "toggle", "seek", "next", "previous", "volume", "mute", "shuffle", "repeat",
         *  "queue_add", "queue_next", "queue_remove", "queue_move", "queue_jump", "play_here". */
        std::string Action;
        /** seek. */
        std::int64_t PosMs = 0;
        /** volume. */
        int Volume = 0;
        /** mute / shuffle. */
        bool bFlag = false;
        /** repeat. */
        ConnectRepeat Repeat = ConnectRepeat::Off;
        /** queue_add / queue_next / play_here. */
        std::vector<JamTrack> Tracks{};
        /** play_here: start index into Tracks. */
        int Index = 0;
        /** queue_remove / queue_move / queue_jump: the playing device's item id. */
        std::string Item{};
        /** queue_move: target index among the whole queue. */
        int ToIndex = 0;
        /** play_here: where the tracks came from. */
        std::optional<ConnectQueueContext> Context{};
    };

    /** @brief Everything the device says about itself and its player right now (IConnectPlayer). */
    struct ConnectLocalState {
        /** Playback state. */
        ConnectPlayState State = ConnectPlayState::Idle;
        /** The loaded track. */
        std::optional<JamTrack> Now;
        /** Live position. */
        std::int64_t PositionMs = 0;
        /** Track length. */
        std::int64_t DurationMs = 0;
        /** Shuffle. */
        bool bShuffle = false;
        /** Repeat. */
        ConnectRepeat Repeat = ConnectRepeat::Off;
        /** Items in the queue. */
        int QueueLen = 0;
        /** Changes whenever the queue does (presence is re-sent on change). */
        std::uint64_t QueueRevision = 0;
    };

    /**
     * @brief The local player as Connect sees it (EngineConnectPlayer over the PlaybackController
     *        and QueueModel; SimulatedConnectPlayer in tests and `ytm-cli connect-client`).
     *
     * Every call returns at once (commands are queued for the playback worker). Tracks are only
     * public metadata and video ids: each device resolves and plays them with its OWN YouTube
     * Music session, so nothing account-related ever crosses between devices (ADR-0036).
     *
     * @note Implementations are thread-safe; ConnectClient calls them from its thread only.
     */
    class IConnectPlayer {
    public:
        virtual ~IConnectPlayer() = default;
        /** @brief Cheap snapshot of the local player. */
        virtual ConnectLocalState GetLocalState() const = 0;
        /** @brief The queue from the current item on (at most Max entries), and the current item's index in the whole queue. */
        virtual std::vector<ConnectQueueEntry> GetQueueFromCurrent(std::size_t Max, int& OutCurrentIndex, int& OutTotal) const = 0;
        /** @brief Where the queue came from. */
        virtual ConnectQueueContext GetContext() const = 0;

        // --- Transport ---
        /** @brief Resumes (or starts the current item). */
        virtual void Play() = 0;
        /** @brief Pauses. */
        virtual void Pause() = 0;
        /** @brief Seeks the current track. */
        virtual void Seek(std::int64_t PositionMs) = 0;
        /** @brief Next item. */
        virtual void Next() = 0;
        /** @brief Previous item (or the start of this one). */
        virtual void Previous() = 0;
        /** @brief Shuffle on or off. */
        virtual void SetShuffle(bool bEnabled) = 0;
        /** @brief Repeat mode. */
        virtual void SetRepeat(ConnectRepeat Mode) = 0;

        // --- Queue edits (item ids are this player's own) ---
        /** @brief Appends Tracks (or inserts them after the current item when bNext). */
        virtual void QueueAdd(const std::vector<JamTrack>& Tracks, bool bNext) = 0;
        /** @brief Removes an upcoming item; false if it isn't there (or is the current one). */
        virtual bool QueueRemove(const std::string& ItemId) = 0;
        /** @brief Moves an item to ToIndex of the whole queue; false if either is out of range. */
        virtual bool QueueMove(const std::string& ItemId, int ToIndex) = 0;
        /** @brief Plays that item now; false if it isn't in the queue. */
        virtual bool QueueJump(const std::string& ItemId) = 0;
        /** @brief Replaces the queue with Tracks and plays Tracks[Index] (play_here). */
        virtual void PlayTracks(const std::vector<JamTrack>& Tracks, int Index, const ConnectQueueContext& Context) = 0;

        // --- Transfer (the handoff, CONNECT.md "Transfer") ---
        /**
         * @brief Target side: replaces the queue with Items (current first), sets the modes and loads
         *        Items[0] **paused** at PositionMs, so its stream is resolved and buffered before the start.
         */
        virtual void PrepareTransfer(const std::vector<JamTrack>& Items, std::int64_t PositionMs, bool bShuffle, ConnectRepeat Repeat,
                                     const ConnectQueueContext& Context) = 0;
        /**
         * @brief A gain on top of the user's volume, 0..1 (the sender's fade-out). 1 restores it.
         */
        virtual void SetFadeGain(float Gain) = 0;
        /** @brief Stops playback after a handoff (pauses, keeps the queue so "play here" again is instant). */
        virtual void StopAfterHandoff() = 0;

        // --- Volume (the app owns it: these ask, the app answers through ConnectClient::SetLocalVolume) ---
        /** @brief A remote asked for this volume (0..100) / mute. */
        virtual void RequestVolume(int Volume, std::optional<bool> bMuted) = 0;

        /**
         * @brief Another device of the group became (true) or stopped being (false) the one that plays,
         *        while this one doesn't. The app then shows that device's track and live position
         *        ("Playing on <device>") instead of its own restored song; the engine player drops a
         *        restored, not-yet-loaded resume cue so nothing local starts by accident.
         */
        virtual void OnRemoteAuthority(bool bRemotePlays) { (void)bRemotePlays; }
    };
} // namespace unsignedhx
