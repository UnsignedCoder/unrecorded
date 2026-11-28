#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "engine/Public/Connect/ConnectPairing.h"
#include "engine/Public/Connect/ConnectTypes.h"
#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Jam/JamServers.h"

namespace unsignedhx {
    class IJamTransport;
    class JamIdentity;

    /** @brief The Connect socket, for the UI. */
    enum class ConnectConnectionState : std::uint8_t {
        /** No group on this device (nothing is sent anywhere). */
        Off,
        /** Opening the socket / handshake. */
        Connecting,
        /** In the group. */
        Connected,
        /** Lost the socket; retrying with backoff. */
        Reconnecting,
    };

    /** @brief Where a pairing is, on either side. */
    enum class ConnectPairingStage : std::uint8_t {
        /** No pairing. */
        None,
        /** Inviter: asking the server for a code. */
        Starting,
        /** Inviter: a code to show (and its QR). */
        CodeShown,
        /** Inviter: someone typed it; exchanging keys. */
        Requested,
        /** Inviter: compare the check code and approve or decline. */
        Confirm,
        /** Joiner: redeeming the code. */
        Joining,
        /** Joiner: compare the check code; the other device approves. */
        JoinerConfirm,
        /** Paired (Message says with whom). */
        Done,
        /** Over without pairing (Message says why). */
        Failed,
    };

    /** @brief A pairing for the UI. Never holds the group secret or the pairing key. */
    struct ConnectPairingState {
        /** Stage. */
        ConnectPairingStage Stage = ConnectPairingStage::None;
        /** This device shows the code (true) or typed one (false). */
        bool bInviter = false;
        /** The code to show, "ABCD-1234" (inviter). Single use, short-lived; never logged. */
        std::string Code;
        /** What the QR code holds: the phone remote's address with the code in the fragment (`#pair=`), which never reaches a server. */
        std::string QrText;
        /** Wall-clock ms when the code stops working. */
        std::int64_t ExpiresAtWallMs = 0;
        /** The 6-digit check code, "042 917" (Confirm / JoinerConfirm). */
        std::string Sas;
        /** The other device's claimed name and type (Confirm / Done). */
        std::string PeerName;
        /** Its kind. */
        ConnectDeviceType PeerType = ConnectDeviceType::Phone;
        /** User-facing outcome (Done / Failed). */
        std::string Message;
    };

    /** @brief One device for the UI (us included). Names and tracks are claims of the user's own devices: plain text. */
    struct ConnectDeviceView {
        /** Device id in the group. */
        std::string Id;
        /** This device. */
        bool bSelf = false;
        /** Its presence arrived (else only the id is known). */
        bool bHasPresence = false;
        /** Name. */
        std::string Name;
        /** Kind. */
        ConnectDeviceType Type = ConnectDeviceType::Desktop;
        /** Can play (a phone remote can't). */
        bool bCanPlay = true;
        /** It is the device that plays (the authority). */
        bool bActive = false;
        /** Playback state. */
        ConnectPlayState State = ConnectPlayState::Idle;
        /** Now playing. */
        std::optional<JamTrack> Now;
        /** Position at the snapshot's SnapshotWallMs (extrapolated while playing). */
        std::int64_t PositionMs = 0;
        /** Track length. */
        std::int64_t DurationMs = 0;
        /** Volume 0..100. */
        int Volume = 100;
        /** Muted. */
        bool bMuted = false;
        /** Shuffle. */
        bool bShuffle = false;
        /** Repeat. */
        ConnectRepeat Repeat = ConnectRepeat::Off;
    };

    /** @brief Everything the UI shows about Connect (copied out under a lock). */
    struct ConnectSnapshot {
        /** Socket. */
        ConnectConnectionState Connection = ConnectConnectionState::Off;
        /** This device is in a group. */
        bool bHasGroup = false;
        /** The group's server (display). */
        std::string ServerUrl;
        /** Its name ("Europe (Ireland)"). */
        std::string ServerLabel;
        /** Whether it proved its identity key (ADR-0190). */
        JamServerTrustState ServerTrust = JamServerTrustState::None;
        /** The phone remote's address on that server ("https://52.19.60.1/connect/"). */
        std::string RemoteUrl;
        /** Our device id in the group. */
        std::string SelfId;
        /** Our name. */
        std::string SelfName;
        /** Every device online, us first. */
        std::vector<ConnectDeviceView> Devices;
        /** The device that plays ("" if none). */
        std::string ActiveDeviceId;
        /** We are it. */
        bool bSelfActive = false;
        /** A pairing in progress (or its outcome). */
        ConnectPairingState Pairing;
        /** A transfer in progress: "sending", "receiving" or "". */
        std::string Transfer;
        /** The other end of it. */
        std::string TransferPeerId;
        /** The last queue a device sent us (queue_request), and whose it is. */
        std::vector<ConnectQueueEntry> RemoteQueue;
        /** Owner of RemoteQueue. */
        std::string RemoteQueueFrom;
        /** Wall-clock ms the positions above refer to. */
        std::int64_t SnapshotWallMs = 0;
    };

    /** @brief Something to tell the user ("Playing on Living room", "That code didn't work"). Text is ours. */
    struct ConnectNotice {
        /** Text. */
        std::string Text;
        /** An error rather than information. */
        bool bError = false;
    };

    /** @brief Listeners, called on the Connect thread: keep them short, never call back into the client synchronously. */
    struct ConnectClientEvents {
        /** The snapshot changed. */
        std::function<void(const ConnectSnapshot&)> OnStateChanged;
        /** A notice. */
        std::function<void(const ConnectNotice&)> OnNotice;
    };

    /** @brief How a ConnectClient runs. */
    struct ConnectClientOptions {
        /** Network (required; outlives the client). The Jam's transport: no YouTube cookie can reach it. */
        IJamTransport* Transport = nullptr;
        /** Local playback (required for playing; null = a remote-only device). */
        IConnectPlayer* Player = nullptr;
        /** This install's key (required): the device key in the group. */
        std::shared_ptr<const JamIdentity> Identity;
        /** Where the group secret is kept (DPAPI); empty = memory only (headless participants). */
        std::filesystem::path GroupFile;
        /** Our name and kind. */
        std::string DeviceName = "Unrecorded";
        ConnectDeviceType DeviceType = ConnectDeviceType::Desktop;
        /** Listeners. */
        ConnectClientEvents Events;
        /** Connect/upgrade timeout. */
        std::chrono::milliseconds ConnectTimeout{10'000};
        /** No frame for this long = dead socket. */
        std::chrono::milliseconds DeadAfter{15'000};
        /** What a target asks for between commit and start (its start latency). */
        std::int64_t TargetLeadMs = 350;
        /** Presence period (5 s; tests shorten it). */
        std::chrono::milliseconds PresenceEvery{5'000};
    };

    /**
     * @brief Unrecorded Connect on this device (plan 10.10, docs/jam/CONNECT.md): its group, its
     *        presence, transfers in and out, remote control in and out. Its own thread.
     *
     * **Threads.** Public methods queue work and return at once. The Connect thread owns the socket
     * handshake, the clock (ClockSync), the device table, pairings, transfers and the presence beat;
     * a reader thread per socket blocks in Receive. The player is touched only through IConnectPlayer.
     *
     * **What leaves the device.** To the server: the group token (derived, never the secret), this
     * install's public key and a signature, and sealed boxes it can't open. To the user's other
     * devices (inside the boxes): the device name and type, now playing (public metadata and video
     * ids), position, volume, shuffle/repeat and the queue. Never a cookie, token or anything of the
     * YouTube session: each device plays with its own (ADR-0036).
     *
     * **Authority.** The device that plays is the authority (ConnectDeviceTable::Resolve). Starting
     * playback here claims `max epoch + 1`; seeing a higher claim stops local playback. Commands
     * and transfers go to the authority, which executes them on its player.
     *
     * @note The snapshot is guarded by SnapshotMutex, the work queue by QueueMutex; everything else
     *       belongs to the Connect thread.
     */
    class ConnectClient {
    public:
        /** @param InOptions Transport and identity are required. */
        explicit ConnectClient(ConnectClientOptions InOptions);
        /** Says goodbye (best effort) and joins the threads. */
        ~ConnectClient();
        ConnectClient(const ConnectClient&) = delete;
        ConnectClient& operator=(const ConnectClient&) = delete;

        // --- Setup ---
        /**
         * @brief Loads the group (if any) and connects to its server. Plan lists the servers a new
         *        group may be made on and a typed code is looked up on (the configured Jam servers),
         *        and gives the trust (pinned keys) of each.
         */
        void Start(JamServerPlan Plan);
        /** @brief Our name and kind (presence; the next pairing). */
        void SetDeviceInfo(std::string Name, ConnectDeviceType Type);
        /** @brief The app's volume and mute (presence; the fade's restore point is the controller's own). */
        void SetLocalVolume(int Volume, bool bMuted);

        // --- Pairing ---
        /** @brief Shows a code for a new device: makes the group first if there is none. */
        void AddDevice();
        /** @brief Stops showing the code / abandons a pairing. */
        void CancelPairing();
        /** @brief The check codes match: let the new device in. */
        void ApprovePairing();
        /** @brief They don't (or the user doesn't know the device). */
        void DeclinePairing();
        /** @brief Joins a group with a code shown on one of its devices (leaves the current group if it works). */
        void JoinWithCode(const std::string& Code);
        /** @brief Clears a finished pairing's outcome from the snapshot. */
        void DismissPairing();

        // --- Group ---
        /** @brief Removes another device: cut off now, its key refused, and the rest of the group moves to a new secret. */
        void RemoveDevice(const std::string& DeviceId);
        /** @brief This device leaves the group and forgets it. */
        void LeaveGroup();

        // --- Playback across devices ---
        /** @brief Moves playback to DeviceId (our own id = "play here"). */
        void TransferTo(const std::string& DeviceId);
        /** @brief Sends a remote-control command to a device (usually the active one). */
        void SendCommand(const std::string& DeviceId, ConnectCommand Command);
        /** @brief Asks a device for its queue (arrives in the snapshot's RemoteQueue). */
        void RequestQueue(const std::string& DeviceId);

        // --- Queries ---
        /** @brief A copy of the current state (any thread). */
        ConnectSnapshot GetSnapshot() const;

        /** @brief Test hook: drops the socket as a network failure would. */
        void DropConnectionForTest();

    private:
        struct Inbound;
        struct State;

        void Post(std::function<void()> Work);
        void Run(std::stop_token Token);

        ConnectClientOptions Options;

        /** Guards Queue and Inbox. */
        mutable std::mutex QueueMutex;
        std::condition_variable_any QueueCv;
        std::deque<std::function<void()>> Queue;
        std::deque<std::unique_ptr<Inbound>> Inbox;

        /** Guards Snapshot. */
        mutable std::mutex SnapshotMutex;
        ConnectSnapshot Snapshot;

        /** Connect-thread state. */
        std::unique_ptr<State> S;
        std::jthread Thread;
    };
} // namespace unsignedhx
