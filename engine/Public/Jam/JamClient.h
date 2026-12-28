#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Jam/DriftController.h"
#include "engine/Public/Jam/JamFollower.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"
#include "engine/Public/Jam/JamTypes.h"

namespace unsignedhx {
    class IJamTransport;
    class JamIdentity;

    /** @brief The self-asserted profile sent in hello (ADR-0063). Nothing else about the account leaves the machine. */
    struct JamProfile {
        /** Display name (1 to 64 characters after the server cleans it). */
        std::string DisplayName;
        /** https avatar on *.ytimg.com / *.ggpht.com, or empty. */
        std::string AvatarUrl;
        /** "UC" + 22 channel id, or empty. */
        std::string ChannelId;
    };

    /** @brief Connection state for the UI. */
    enum class JamConnectionState : std::uint8_t {
        /** Not in a Jam. */
        Idle,
        /** Creating/resolving the room, opening the socket, or in the handshake. */
        Connecting,
        /** Live. */
        Connected,
        /** Lost the socket; retrying with backoff (open loop meanwhile). */
        Reconnecting,
        /** Over for good (left, kicked, room closed, replaced, failed): see EndReason. */
        Ended,
    };

    /** @brief How far the Jam server has proven who it is (ADR-0190). */
    enum class JamServerTrustState : std::uint8_t {
        /** Not in a Jam. */
        None,
        /** No pinned key (a custom server without `jam.server_key`): TLS only. */
        Unverified,
        /** Pinned, and the current connection hasn't proven the key yet (nothing personal sent). */
        Verifying,
        /** The server signed our nonce with a pinned key. */
        Verified,
    };

    /** @brief Something the UI should tell the user. */
    struct JamNotice {
        /** What kind. */
        enum class Kind : std::uint8_t {
            /** Plain information ("Link copied", "Reconnected"). */
            Info,
            /** We became host ("You're the DJ now"). */
            HostGranted,
            /** Rate limited: RetryAfterMs says when to try again. */
            RateLimited,
            /** A command was refused or failed. */
            Error,
            /** The Jam ended (kicked, closed, replaced, left). */
            Ended,
        };
        Kind Type = Kind::Info;
        /** User-facing text (ours, never server text except validated error codes mapped to ours). */
        std::string Text;
        /** For RateLimited. */
        std::int64_t RetryAfterMs = 0;
    };

    /** @brief Everything the UI shows about the Jam (copied out under a lock, any thread). */
    struct JamClientSnapshot {
        /** Connection. */
        JamConnectionState Connection = JamConnectionState::Idle;
        /** The room (valid once HasRoom). */
        JamRoomState Room;
        /** A snapshot arrived at least once in this Jam. */
        bool bHasRoom = false;
        /** Our participant id in this room. */
        std::string SelfId;
        /** We hold the host seat. */
        bool bIsHost = false;
        /** `unrecorded://jam/<token>` (creator, or after a rotation; guests get the link they used). */
        std::string ShareLink;
        /** The server (display only). */
        std::string ServerUrl;
        /** Its name ("Europe (Ireland)"), or the URL for a custom server. */
        std::string ServerLabel;
        /** Whether it proved its identity key (ADR-0190). */
        JamServerTrustState ServerTrust = JamServerTrustState::None;
        /** Public fingerprint of the key that signed (when Verified), "a1b2 c3d4 e5f6 0718". */
        std::string ServerKeyFingerprint;
        /** The proof was bound to the TLS certificate this connection got. */
        bool bServerChannelBound = false;
        /** Follower status (drift, region, hard-seek-only). */
        JamSyncStatus Sync;
        /** Show the "Resyncing" pill (seq gap, reconnecting, or open loop past 10 s). */
        bool bResyncing = false;
        /** Server limits. */
        JamLimits Limits;
        /** RTT of the clock-sync sample in use. */
        double ClockRttMs = 0.0;
        /** Why it ended (user-facing), when Connection is Ended. */
        std::string EndReason;
    };

    /** @brief Listeners. Called on the Jam thread: keep them short and never call back synchronously into the client from them. */
    struct JamClientEvents {
        /** The snapshot changed. */
        std::function<void(const JamClientSnapshot&)> OnStateChanged;
        /** A chat message arrived (not called for the backfill in a snapshot). */
        std::function<void(const JamChatMessage&)> OnChat;
        /** A reaction burst arrived. */
        std::function<void(const std::vector<JamReaction>&)> OnReactions;
        /** A notice. */
        std::function<void(const JamNotice&)> OnNotice;
    };

    /** @brief How a JamClient runs. */
    struct JamClientOptions {
        /** Network (required; must outlive the client). */
        IJamTransport* Transport = nullptr;
        /** Local playback to drive; null = no audio (headless, observing only). */
        IJamPlayer* Player = nullptr;
        /** This install's key (required). */
        std::shared_ptr<const JamIdentity> Identity;
        /** Self-asserted profile. */
        JamProfile Profile;
        /** Listeners. */
        JamClientEvents Events;
        /** Drift thresholds. */
        DriftConfig Drift;
        /** Socket connect/upgrade timeout. */
        std::chrono::milliseconds ConnectTimeout{10'000};
        /** The socket counts as dead after this long without any frame. */
        std::chrono::milliseconds DeadAfter{12'000};
        /**
         * Reconnect attempts before giving up (the M10 exit asks for long resilience). With the
         * 0.5 s doubling to 15 s backoff, 30 waits average about 6.5 minutes (4.5 to 8.5 with the
         * jitter), plus up to the connect timeout per attempt.
         */
        int MaxReconnectAttempts = 30;
    };

    /**
     * @brief The engine's Jam client (10.6): one room, one WebSocket, its own thread.
     *
     * **Threads.** Every public method only queues work and returns at once (the GUI never
     * blocks). The Jam thread does everything else: REST calls, the socket handshake, sending,
     * clock sync, seq tracking, the room copy and the JamFollower ticks (~10 Hz, plus exact
     * wake-ups for scheduled starts). A per-connection reader thread blocks in Receive and
     * hands complete frames to the Jam thread. The audio thread is never touched: the follower
     * talks to IJamPlayer, which queues commands for the playback worker.
     *
     * **Protocol (JAM_PROTOCOL.md).** challenge → (pinned server: server_auth with a fresh nonce →
     * server_proof, verified against the pinned key, the room and the TLS certificate; any failure
     * ends the Jam before hello, ADR-0190) → hello signed with the install key (the creator also
     * presents host_token, once) → welcome + state_snapshot. A pinned server also signs a REST
     * pre-flight (`POST /v1/server-auth`) before CreateRoom or ResolveJoin. Every inbound frame is
     * size-capped and schema-validated (JamProtocol) before it is looked at; unknown types are
     * dropped. seq gaps trigger `resync` (SeqTracker). Clock sync: 8 pings 100 ms apart on
     * connect, 4 every 30 s, minimum-RTT of the last 16 (ClockSync), plus a keep-alive ping
     * after 4 s of silence; no frame for DeadAfter = dead socket. Host: a 1 Hz `playhead` pulse
     * read from the local sample clock, stamped `sampled_at_server_ms = server_now()`.
     *
     * **Resilience.** A dropped socket reconnects with exponential backoff (0.5 s doubling to
     * 15 s, ±30% jitter); the reconnect hello brings a fresh snapshot. Meanwhile the follower
     * runs open loop for 10 s, then holds (Resyncing). Terminal closes end the Jam: 4003 kicked,
     * 4004 room closed / link no longer valid, 4005 replaced by another instance with this key,
     * 4001 handshake refused. `rate_limited` errors and the client's own token buckets (chat
     * 5 / 1 per s, reactions 10 / 3 per s) surface as RateLimited notices.
     *
     * **Secrets.** host_token and participant_token stay in this object: never logged, never
     * in a snapshot. Only the JamProfile claims leave the machine; no YouTube cookie or token
     * is ever sent (the transport doesn't even share a session with the YouTube client).
     *
     * @note Snapshot state is guarded by SnapshotMutex; the command queue by QueueMutex; all
     *       other members belong to the Jam thread.
     * @see docs/jam/JAM_CLIENT_SYNC.md, ADR-0066, ADR-0071 to ADR-0074
     */
    class JamClient {
    public:
        /** @param InOptions Transport and identity are required. */
        explicit JamClient(JamClientOptions InOptions);
        /** Leaves the room (best effort) and joins the threads. */
        ~JamClient();

        JamClient(const JamClient&) = delete;
        JamClient& operator=(const JamClient&) = delete;

        // --- Session ---
        /** @brief Creates a room on ServerUrl (unverified: no pinned key) and joins it as host. */
        void Create(const std::string& ServerUrl, const std::string& RoomName);
        /**
         * @brief Creates a room on the first server of Plan that takes it (the fastest first when
         *        Plan.bByLatency; the round trips are measured once per JamClient).
         */
        void Create(JamServerPlan Plan, const std::string& RoomName);
        /** @brief Joins by share link or bare join token on ServerUrl (unverified: no pinned key). */
        void Join(const std::string& ServerUrl, const std::string& LinkOrToken);
        /**
         * @brief Joins on the first server of Plan that knows the join token (404 moves on to the
         *        next one), the fastest first when Plan.bByLatency.
         */
        void Join(JamServerPlan Plan, const std::string& LinkOrToken);
        /** @brief Leaves (the Jam ends for us; others stay). */
        void Leave();
        /** @brief Profile for the next hello. */
        void SetProfile(JamProfile Profile);

        // --- Anyone ---
        /** @brief Adds a track to the room queue (FR-04). */
        void AddToQueue(const JamTrack& Track);
        /** @brief Sends a chat line (plain text, 1 to 500 characters). */
        void SendChat(const std::string& Text);
        /** @brief Sends one of the 12 reactions. */
        void React(const std::string& Emoji);

        // --- Host only (refused locally with a notice otherwise) ---
        void Play();
        void Pause();
        /** @brief Seeks the room to PositionMs. */
        void Seek(std::int64_t PositionMs);
        /** @brief Skips the current item. */
        void Skip();
        /** @brief Removes an upcoming item. */
        void RemoveFromQueue(const std::string& ItemId);
        /** @brief Moves an upcoming item. */
        void MoveInQueue(const std::string& ItemId, int ToIndex);
        /** @brief Kicks a participant (denylists their key in this room, FR-14). */
        void Kick(const std::string& ParticipantId);
        /** @brief Hands the host seat to someone else. */
        void TransferHost(const std::string& ParticipantId);
        /** @brief New join link; the old one stops working (after a kick, so the kicked can't come back with a new key). */
        void RotateJoinLink();

        // --- Queries ---
        /** @brief A copy of the current state (any thread). */
        JamClientSnapshot GetSnapshot() const;

        /**
         * @brief Test hook (chaos-lite, 10.8.3): drops the socket as a network failure would; the
         *        reconnect is held back for Outage.
         */
        void DropConnectionForTest(std::chrono::milliseconds Outage = std::chrono::milliseconds{0});
        /** @brief Test hook: vanishes like a killed process (no leave, no reconnect). */
        void CrashForTest();

        /** @brief Re-sends of one command after the server answered `internal` (ADR-0239). */
        static constexpr int MaxCommandRetries = 2;
        /** @brief Refused resyncs in a row before the client reconnects for a fresh snapshot. */
        static constexpr int MaxResyncFailures = 3;
        /**
         * @brief True for a command that is safe to send again after an `internal` error, which
         *        can come after the change was saved (ADR-0239): applying it twice ends in the same
         *        state. queue_remove, queue_move, transfer_host, kick, playback play, pause, seek,
         *        or skip with from_item_id, and queue_add or chat that carry a cmd_id (the server
         *        applies one cmd_id once). Not queue_add or chat without one, nor
         *        rotate_join_token, which would happen twice, nor anything unacknowledged
         *        (playhead, reaction).
         * @note Public for tests.
         */
        static bool IsRetrySafe(std::string_view Type, const nlohmann::json& Payload);

    private:
        struct Inbound;
        struct State;

        void Post(std::function<void()> Work);
        /** Queues a host-only command: refused with a notice unless live and host. */
        void PostHost(std::function<void()> Body);
        /**
         * Jam thread: validates and sends one command. A retry-safe one is remembered until its
         * answer, so an `internal` error can re-send it (Attempt counts re-sends, ADR-0239).
         * @return False only when the command doesn't pass the protocol schema (nothing sent).
         */
        bool SendNow(std::string_view Type, const nlohmann::json& Payload, int Attempt = 0);
        /** Jam thread: a fresh cmd_id (16 base64url characters) for queue_add or chat. */
        std::string NewCommandId();
        void Run(std::stop_token Token);
        /** Jam thread: Plan's servers in the order to try them (measures and caches the round trips for "Auto"). */
        std::vector<JamServerTarget> OrderServers(const JamServerPlan& Plan);
        /**
         * Jam thread: the REST pre-flight for a pinned server (POST /v1/server-auth, ADR-0190).
         * @return The verified proof; CryptoError when the server failed verification (Message
         *         names the check), another code when it was unreachable or busy.
         */
        Result<JamServerAuthResult> AuthenticateRest(const JamServerTarget& Target, const JamServerAddress& Address);

        JamClientOptions Options;

        /** Jam thread: the candidate list LatencyOrder was measured for ("" = not measured yet). */
        std::string LatencyKey;
        /** Jam thread: those candidates, fastest first. */
        std::vector<std::string> LatencyOrder;

        /** Guards Queue and Inbox. */
        mutable std::mutex QueueMutex;
        std::condition_variable_any QueueCv;
        std::deque<std::function<void()>> Queue;
        std::deque<std::unique_ptr<Inbound>> Inbox;

        /** Guards Snapshot. */
        mutable std::mutex SnapshotMutex;
        JamClientSnapshot Snapshot;

        /** Jam-thread state (connection, room, clock, follower). */
        std::unique_ptr<State> S;
        std::jthread Thread;
    };
} // namespace unsignedhx
