#pragma once
#include <cstdint>
#include <memory>
#include <string>

#include "engine/Public/Cache/OfflineDownloader.h"
#include "engine/Public/InnerTube/AccountManager.h"
#include "engine/Public/Connect/ConnectClient.h"
#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Library/LibrarySyncScheduler.h"
#include "engine/Public/Migration/MigrationService.h"
#include "engine/Public/Net/NetworkPolicy.h"
#include "engine/Public/Playback/BackendPolicy.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Playback/SleepTimer.h"

/**
 * Engine API v1 events (docs/ENGINE_API.md, "Event catalogue").
 *
 * Published on Engine::Events() from engine threads. Listeners must be short and must not
 * call back into the engine synchronously: UI adapters queue them to their own thread
 * (Qt: queued invoke to the GUI thread; ui/web: JSON-RPC notifications).
 */
namespace unsignedhx::Events {
    /** Signed-in account changed (sign-in, sign-out, Premium status read). */
    struct AccountChanged {
        /** True if a session is loaded. */
        bool bSignedIn = false;
        /** The account; empty when signed out or not fetched yet. Never contains secrets. */
        AccountInfo Account;
    };

    /**
     * The identity requests act as changed (v7): a user switch, a reset to the default identity
     * on sign-in or sign-out, or a fallback because the stored brand account or Google account
     * is no longer in the session (bDegraded, with Reason for the toast). The library, queue
     * and history now belong to Identity; UIs reload their pages. AccountChanged follows.
     */
    struct IdentityChanged {
        /** The identity now active. */
        AccountIdentity Identity;
        /** True when the engine fell back on its own (the chosen identity was not available). */
        bool bDegraded = false;
        /** Why it fell back (empty for a user switch). No names or ids. */
        std::string Reason;
    };

    /**
     * v13: the user's default account (EngineOptions::DefaultAccountKey) is not signed in to
     * this session, so startup opened another identity. Non-fatal, a notice only: UIs show
     * "Your default account isn't signed in, so Unrecorded opened <OpenedName>." Published at
     * most once per start, after IdentityChanged if startup also switched.
     */
    struct DefaultAccountUnavailable {
        /** Display name of the account that opened instead (from the accounts list; may be empty). No ids. */
        std::string OpenedName;
    };

    /** Native vs. fallback decision (startup, or a later canary). */
    struct BackendChanged {
        BackendDecision Decision;
    };

    /** Anything about playback changed (state, track, position tick ~1 Hz). */
    struct PlaybackChanged {
        PlaybackSnapshot Snapshot;
    };

    /** One play-instance event (history, AI, Jam). */
    struct PlaybackInstance {
        PlaybackInstanceEvent Event;
    };

    /** The queue changed; `Revision` backs optimistic concurrency (AI_AND_MCP §5). */
    struct QueueChanged {
        std::uint64_t Revision = 0;
    };

    /** Network went offline or came back. */
    struct NetworkChanged {
        bool bOnline = true;
    };

    /**
     * v22: what the engine does on the current network changed (ADR-0342): the network kind,
     * Data Saver or the user's per-network settings moved the stream quality, prefetch or
     * downloads. Also sent once at startup, and (v24) whenever the settings themselves changed.
     */
    struct NetworkPolicyChanged {
        NetworkPolicyDecision Decision;
    };

    /**
     * v22: the sleep timer started, stopped or ticked (ADR-0344). At most once per second while
     * it runs, plus every start, cancel and expiry. bEnded: it fired (paused or stopped after the
     * track); State.Mode is Off then.
     */
    struct SleepTimerChanged {
        SleepTimerState State;
        bool bEnded = false;
    };

    /** A new library snapshot is live (`library-updated`). */
    struct LibraryUpdated {
        std::shared_ptr<const LibrarySnapshot> Library;
    };

    /** Library sync progress (full syncs only; targeted refreshes after an edit publish LibraryUpdated alone). */
    struct LibrarySyncProgress {
        /** What is being synced ("playlists", "albums", ...). */
        std::string Stage;
        /** Finished items so far and the total (0 if unknown). */
        int Done = 0;
        int Total = 0;
        /** True on the final event. */
        bool bFinished = false;
        /** Error text if the sync failed. */
        std::string Error;
        /** v8: why this sync runs (sign-in, account switch, first start, periodic, focus, manual, ...). */
        SyncTrigger Trigger = SyncTrigger::Manual;
    };

    /** The Jam's state changed (connection, room, participants, queue, sync). v8. */
    struct JamChanged {
        JamClientSnapshot Snapshot;
    };

    /** A Jam chat message arrived. Text is plain text from another participant. v8. */
    struct JamChat {
        JamChatMessage Message;
    };

    /** A Jam reaction burst arrived (floating emoji). v8. */
    struct JamReactions {
        std::vector<JamReaction> Reactions;
    };

    /** Something to tell the user about the Jam ("You're the DJ now", rate limited, ended). v8. */
    struct JamNoticeRaised {
        JamNotice Notice;
    };

    /** Unrecorded Connect's state changed (group, devices, who plays, pairing, transfer). v18. */
    struct ConnectChanged {
        ConnectSnapshot Snapshot;
    };

    /** Something to tell the user about Connect. Text is ours. v18. */
    struct ConnectNoticeRaised {
        ConnectNotice Notice;
    };

    /** Another of the user's devices asked this one for a volume (0..100) or mute; the app applies it. v18. */
    struct ConnectVolumeRequested {
        int Volume = 0;
        /** Set when the request was for mute. */
        std::optional<bool> bMuted;
    };

    /** Offline download progress (Engine::DownloadTracks). v3. */
    struct DownloadProgressChanged {
        DownloadProgress Progress;
    };

    /**
     * v24: one track's download state changed, or its bytes (at most about 4 per second); nullopt
     * when many tracks did at once (queued, cancelled, removed): re-read what you show.
     */
    struct DownloadItemChanged {
        std::optional<DownloadItem> Item;
    };

    /**
     * v17: the migration or the two-way sync changed (Spotify connection, source counts, job
     * progress, review, sync pairs and their pending plans). Throttled to about 3 per second during
     * a job. Never carries tokens; every title in it is untrusted plain text.
     */
    struct MigrationChanged {
        MigrationSnapshot Snapshot;
    };
} // namespace unsignedhx::Events
