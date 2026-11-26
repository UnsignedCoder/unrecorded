#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Mcp/ToolRegistry.h"

namespace unsignedhx {
    /** @brief The local user's role in a Jam, for the AI write rules (AI_AND_MCP M3). */
    enum class JamRole : std::uint8_t {
        /** Not in a Jam. */
        None,
        /** Hosting: AI writes are allowed, always prompted, with a "this affects everyone" warning. */
        Host,
        /** A guest: every AI write is refused (queue and playback_control). */
        Guest,
    };

    /**
     * @brief Where the ConsentGate learns the Jam role. The Jam client (Phase 10) implements it;
     *        until then the app passes a source that always says None.
     */
    class IJamRoleSource {
    public:
        virtual ~IJamRoleSource() = default;
        /** @brief Current role. Called on a worker thread; must be cheap and thread-safe. */
        virtual JamRole GetJamRole() const = 0;
    };

    /** @brief A track as the app knows it (canonical metadata, sanitised). Never the AI's text. */
    struct ConsentTrack {
        /** 11-character video id. */
        std::string VideoId;
        /** Canonical title from the app's metadata (sanitised, capped). */
        std::string Title;
        /** Canonical artist names joined with ", " (sanitised, capped). */
        std::string Artists;
        /** Duration in seconds (0 when unknown). */
        int DurationSeconds = 0;
    };

    /**
     * @brief The effect of an AI write, computed **by the app** from its own state and canonical
     *        metadata. The consent dialog shows only this, never free text from the AI (B1).
     */
    struct WriteProposal {
        /** The tool asking (`queue_add`, `queue_replace`, `playback_control`). */
        std::string ToolName;
        /** App-written one-line summary ("Add 5 songs after the current song"). */
        std::string Summary;
        /** The tracks the write adds (resolved and confirmed playable), in order. */
        std::vector<ConsentTrack> Tracks;
        /** Upcoming queue before the write (current item first), capped for display. */
        std::vector<ConsentTrack> QueueBefore;
        /** Upcoming queue after the write, same window. */
        std::vector<ConsentTrack> QueueAfter;
        /** Items the write removes from the queue (queue_replace). */
        int RemovedCount = 0;
        /** True when the write would leave the queue empty, or replace it entirely. Never grantable. */
        bool bReplacesOrEmptiesQueue = false;
        /** Budget units this write uses (tracks for queue_add, 1 for playback_control). */
        int BudgetUnits = 1;
    };

    /** @brief What the user picked in the consent dialog. Deny is the default (Enter / Esc / timeout). */
    enum class ConsentChoice : std::uint8_t {
        /** Refuse this write. */
        Deny,
        /** Allow this one write. */
        AllowOnce,
        /** Allow this one and grant this tool to this client with a budget (only when offered). */
        AllowWithGrant,
    };

    /** @brief How a write request ended. */
    enum class ConsentVerdict : std::uint8_t {
        /** The user allowed it in the dialog. */
        AllowedOnce,
        /** An active grant with budget left covered it (no dialog). */
        AllowedByGrant,
        /** The user denied it. */
        Denied,
        /** Nobody answered within the timeout (treated as Deny). */
        TimedOut,
        /** Refused without asking: Jam guest, suspended or switched-off client, AI disabled, a prompt already pending. */
        Refused,
        /** The call was cancelled (client cancel, disconnect, shutdown) while waiting. */
        Cancelled,
    };

    /** @brief Result of ConsentGate::RequestWrite. */
    struct ConsentOutcome {
        /** True for AllowedOnce / AllowedByGrant. */
        bool bAllowed = false;
        /** What happened. */
        ConsentVerdict Verdict = ConsentVerdict::Denied;
        /** App-written reason, safe to return to the model ("The user denied the change."). */
        std::string Reason;
    };

    /** @brief A consent dialog to show. The app's presenter renders it; the gate owns its lifetime. */
    struct ConsentPrompt {
        /** Unique per prompt; pass it back to Resolve(). */
        std::uint64_t PromptId = 0;
        /** Verified caller. */
        AiCaller Caller;
        /** The app-computed effect. */
        WriteProposal Proposal;
        /** True if "Allow for this session" may be offered (never for replace/empty or in a Jam). */
        bool bGrantOffered = false;
        /** Text of the grant ("up to 30 songs per 15 minutes"), empty when not offered. */
        std::string GrantDescription;
        /** True when hosting a Jam: the dialog warns that everyone in the Jam hears the change. */
        bool bJamHostWarning = false;
        /** Allow buttons stay disabled until this long after the dialog is shown (700 ms). */
        std::chrono::milliseconds ButtonLock{700};
        /** The prompt auto-denies after this long. */
        std::chrono::milliseconds Timeout{60'000};
    };

    /**
     * @brief The app's side of consent: shows and closes dialogs (and the tray toast that opens
     *        one when the window is minimised). Implemented by the Qt AiBridge.
     *
     * Calls arrive on worker threads; the implementation marshals to the GUI thread.
     * @warning A toast button must never approve; it can only open the dialog.
     */
    class IConsentPresenter {
    public:
        virtual ~IConsentPresenter() = default;
        /** @brief Show the dialog (Deny focused). The gate starts the button lock now. */
        virtual void ShowPrompt(const ConsentPrompt& Prompt) = 0;
        /** @brief Close the dialog: resolved, timed out or cancelled. */
        virtual void ClosePrompt(std::uint64_t PromptId) = 0;
        /** @brief A client was suspended after repeated denials (prompt-spam lockout). */
        virtual void OnClientSuspended(const AiCaller& Caller) = 0;
    };

    /** @brief A session grant: one tool, one client, a rolling budget. */
    struct ConsentGrant {
        /** Client the grant belongs to. */
        std::string ClientId;
        /** Client display name (verified). */
        std::string DisplayName;
        /** Tool granted. */
        std::string ToolName;
        /** Units allowed per window. */
        int BudgetUnits = 0;
        /** Units used in the current window. */
        int UsedUnits = 0;
        /** Rolling window. */
        std::chrono::minutes Window{15};
    };

    /** @brief Limits and timings. Defaults are the audited values (AI_AND_MCP §2 "Consent gate"). */
    struct ConsentGateConfig {
        /** Allow buttons are inert for this long after showing (700 ms). Enforced here, not only in QML. */
        std::chrono::milliseconds ButtonLock{700};
        /** Unanswered prompts deny after this long. */
        std::chrono::milliseconds PromptTimeout{60'000};
        /** Grant budget for queue_add: tracks per window. */
        int QueueAddGrantTracks = 30;
        /** Grant budget for playback_control: actions per window. */
        int PlaybackGrantActions = 20;
        /** Grant budget window. */
        std::chrono::minutes GrantWindow{15};
        /** Denials (and timeouts) within DenialWindow that suspend a client. */
        int DenialsToSuspend = 3;
        /** Window for counting denials. */
        std::chrono::minutes DenialWindow{5};
    };

    /**
     * @brief Every AI write goes through here, for external clients and the built-in assistant alike.
     *
     * Rules (docs/ai/AI_AND_MCP.md "Consent gate", audit B1/M3/m4/m5):
     * - Deny is the default. The dialog shows the app-computed WriteProposal only.
     * - Allow buttons are locked for 700 ms after the dialog shows; an early Allow is ignored here
     *   too, so a skin or a stray key can't bypass it.
     * - Unanswered prompts deny after PromptTimeout.
     * - At most one pending prompt per client; a second write while one is pending is Refused.
     * - DenialsToSuspend denials/timeouts within DenialWindow suspend the client until the user
     *   re-enables it (prompt-spam lockout).
     * - Session grants: one tool, one client, a rolling budget, offered only for `queue_add` and
     *   `playback_control`, **never** for `queue_replace` or anything that replaces or empties the
     *   queue, and never while hosting a Jam (each write then prompts with a warning).
     * - Jam guests: every AI write is Refused.
     * - Disabled clients, suspended clients and "AI disabled" are Refused without a prompt.
     *
     * Undo snapshots and queue revisions are the tool layer's job (it snapshots before applying an
     * allowed write); the gate only decides.
     *
     * @note Thread-safe. RequestWrite blocks its (worker) caller until decided; Resolve and the
     *       management calls come from the GUI thread. The clock is injectable for tests.
     */
    class ConsentGate {
    public:
        /** @brief Steady clock, injectable for tests. */
        using Clock = std::chrono::steady_clock;
        /** @brief Clock source. */
        using NowFunction = std::function<Clock::time_point()>;

        /**
         * @brief Builds the gate.
         * @param InConfig Limits and timings.
         * @param InJam Jam role source (may be null: treated as not in a Jam).
         * @param InNow Clock (tests step it).
         */
        explicit ConsentGate(ConsentGateConfig InConfig = {}, const IJamRoleSource* InJam = nullptr, NowFunction InNow = [] { return Clock::now(); });
        ~ConsentGate();
        ConsentGate(const ConsentGate&) = delete;
        ConsentGate& operator=(const ConsentGate&) = delete;

        /** @brief Sets the presenter (null: every prompt is refused, as there is nobody to ask). */
        void SetPresenter(IConsentPresenter* InPresenter);

        // --- Decisions (worker threads) ---

        /**
         * @brief Decides an AI write. Blocks the calling worker until a grant covers it, the user
         *        answers, the prompt times out, or Cancel fires.
         * @param Caller Verified caller.
         * @param Proposal App-computed effect (validated, ids resolved, revision checked).
         * @param Cancel Cancellation of the tool call.
         * @return The outcome (never an error: refusals are outcomes with a reason).
         */
        ConsentOutcome RequestWrite(const AiCaller& Caller, const WriteProposal& Proposal, std::stop_token Cancel);

        // --- User answers (GUI thread) ---

        /**
         * @brief The user's answer to a prompt.
         * @param PromptId From ConsentPrompt.
         * @param Choice Deny / AllowOnce / AllowWithGrant (AllowWithGrant only if offered).
         * @return InvalidState if an Allow came inside the button lock (the prompt stays open),
         *         NotFound for an unknown or already closed prompt, InvalidArgument for a grant
         *         that wasn't offered.
         */
        Result<void> Resolve(std::uint64_t PromptId, ConsentChoice Choice);

        /** @brief The prompt currently waiting for the user, if any (the dialog model reads it). */
        std::optional<ConsentPrompt> GetPendingPrompt() const;

        // --- Management (activity panel, "Disconnect all AI") ---

        /** @brief Active grants. */
        std::vector<ConsentGrant> ListGrants() const;
        /** @brief Removes one client's grants. */
        void RevokeGrants(const std::string& ClientId);
        /** @brief Master switch: false refuses every write, cancels pending prompts and revokes all grants. */
        void SetAiEnabled(bool bEnabled);
        /** @brief Per-client switch: false refuses its writes, cancels its prompt and revokes its grants. */
        void SetClientEnabled(const std::string& ClientId, bool bEnabled);
        /** @brief True if the client is switched off or suspended. */
        bool IsClientBlocked(const std::string& ClientId) const;
        /** @brief True if the client was suspended by the prompt-spam lockout. */
        bool IsClientSuspended(const std::string& ClientId) const;
        /** @brief Lifts a suspension (the user re-enabled the client) and clears its denial count. */
        void Reinstate(const std::string& ClientId);
        /** @brief Cancels every pending prompt (denied as Cancelled). */
        void CancelAllPending();

    private:
        /** A prompt waiting for an answer. */
        struct Pending {
            ConsentPrompt Prompt;
            Clock::time_point ShownAt;
            std::optional<ConsentChoice> Answer;
            bool bCancelled = false;
        };
        /** A grant's usage history inside its rolling window. */
        struct GrantState {
            ConsentGrant Grant;
            std::deque<std::pair<Clock::time_point, int>> Uses;
        };

        /** Budget for a grantable tool, 0 if the tool is never grantable. */
        int GrantBudgetFor(const std::string& ToolName) const;
        /** Drops uses older than the window; returns the units still in use. Caller holds Mutex. */
        int PruneUses(GrantState& State, Clock::time_point Now) const;
        /** Records a denial/timeout and suspends at the threshold. Caller holds Mutex. Returns true if now suspended. */
        bool CountDenial(const std::string& ClientId, Clock::time_point Now);

        /** Limits. */
        ConsentGateConfig Config;
        /** Jam role (not owned, may be null). */
        const IJamRoleSource* Jam = nullptr;
        /** Clock. */
        NowFunction Now;

        /** Guards everything below. */
        mutable std::mutex Mutex;
        /** Wakes RequestWrite waiters. */
        std::condition_variable_any Changed;
        /** Presenter (not owned). */
        IConsentPresenter* Presenter = nullptr;
        /** Master switch. */
        bool bAiEnabled = true;
        /** Next prompt id. */
        std::uint64_t NextPromptId = 1;
        /** Pending prompts by id (at most one per client). */
        std::map<std::uint64_t, Pending> Prompts;
        /** Grants by (client, tool). */
        std::map<std::pair<std::string, std::string>, GrantState> Grants;
        /** Recent denials per client. */
        std::map<std::string, std::deque<Clock::time_point>> Denials;
        /** Suspended clients. */
        std::set<std::string> Suspended;
        /** Clients switched off by the user. */
        std::set<std::string> Disabled;
    };

    /** @brief Stable lower-case name of a verdict for logs and the activity panel. */
    const char* ConsentVerdictName(ConsentVerdict Verdict);
} // namespace unsignedhx
