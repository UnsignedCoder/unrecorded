#pragma once
#include <memory>

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;
    class TaskPool;
    class ConsentGate;
    class AiActivityLog;
    class ToolRegistry;
    class StatsService;
    class MusicToolset;
    class McpService;
    class EngineToolHost;
    struct ConsentPrompt;
    struct McpPairingRequest;
    struct AiCaller;

    /**
     * @brief The AI side of the Qt app (QML singleton `Ai`): MCP on/off, the consent and pairing
     *        dialogs, the activity panel, per-client switches, "Disconnect all AI", the privacy
     *        switches and the client setup snippets (plans 13.3, 13.5, 13.6, 13.9).
     *
     * It owns the engine-side pieces (ToolRegistry, ConsentGate, AiActivityLog, MusicToolset over
     * EngineToolHost, StatsService, McpService on its own TaskPool) and implements the two
     * presenters, marshalling every call to the GUI thread.
     *
     * Rules it enforces on the UI side (the engine enforces them again):
     * - Deny is the default; Allow is inert for 700 ms after a dialog shows (`allowUnlocked`).
     * - The dialog shows the app-computed proposal only.
     * - When the window isn't active, a tray notification says a request is waiting. It only
     *   brings the window up; it never approves.
     *
     * The built-in assistant (13.7) reaches the same registry and gate through `Shared()`.
     *
     * @note GUI thread only (the presenter callbacks post to it).
     */
    class AiBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Ai)
        QML_SINGLETON
        /** Settings > AI master switch (`ai.mcp.enabled`, off by default). */
        Q_PROPERTY(bool mcpEnabled READ IsMcpEnabled NOTIFY stateChanged)
        /** The pipe is listening. */
        Q_PROPERTY(bool mcpRunning READ IsMcpRunning NOTIFY stateChanged)
        /** Last security alert (squatting, a stolen pairing), empty when none. */
        Q_PROPERTY(QString securityAlert READ GetSecurityAlert NOTIFY stateChanged)
        /** Paired clients: [{clientId, name, image, signer, enabled, suspended, lastSeen, connected}]. */
        Q_PROPERTY(QVariantList clients READ GetClients NOTIFY clientsChanged)
        /** Activity, newest first: [{id, time, client, tool, outcome, detail, undoable, undone}]. */
        Q_PROPERTY(QVariantList activity READ GetActivity NOTIFY activityChanged)
        /** Session grants: [{clientId, client, tool, used, budget, minutes}]. */
        Q_PROPERTY(QVariantList grants READ GetGrants NOTIFY activityChanged)
        /** The consent request on screen, or an empty map. */
        Q_PROPERTY(QVariantMap consent READ GetConsent NOTIFY consentChanged)
        /** The pairing request on screen, or an empty map. */
        Q_PROPERTY(QVariantMap pairing READ GetPairing NOTIFY pairingChanged)
        /** False during the 700 ms after a dialog shows. */
        Q_PROPERTY(bool allowUnlocked READ IsAllowUnlocked NOTIFY lockChanged)
        /** Absolute path of unrecorded-mcp.exe (for the setup snippets). */
        Q_PROPERTY(QString shimPath READ GetShimPath CONSTANT)
        /** "AI sessions don't train my recommendations" (default on): AI plays aren't reported to YouTube Music. */
        Q_PROPERTY(bool aiDoesNotTrain READ IsAiNotTraining WRITE SetAiNotTraining NOTIFY stateChanged)
        /** Playlist names may be returned by get_library_overview (default off). */
        Q_PROPERTY(bool sharePlaylistNames READ IsSharingPlaylistNames WRITE SetSharePlaylistNames NOTIFY stateChanged)
        /** AI-queued plays are left out of stats and Liner Notes (default off). */
        Q_PROPERTY(bool excludeAiFromStats READ IsExcludingAiFromStats WRITE SetExcludeAiFromStats NOTIFY stateChanged)

    public:
        /** @brief What the built-in assistant (13.7) shares with external clients. */
        struct SharedParts {
            ToolRegistry* Registry = nullptr;
            ConsentGate* Gate = nullptr;
            AiActivityLog* Activity = nullptr;
        };

        /** @param InEngine The engine (null in QML tests: MCP stays off, the models still work). */
        explicit AiBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~AiBridge() override;
        /** @brief QML singleton factory. */
        static AiBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);
        /** @brief The registry, gate and log of the running singleton (nulls before it exists). */
        static SharedParts Shared();

        bool IsMcpEnabled() const { return bMcpEnabled; }
        bool IsMcpRunning() const;
        QString GetSecurityAlert() const { return SecurityAlert; }
        QVariantList GetClients() const;
        QVariantList GetActivity() const;
        QVariantList GetGrants() const;
        QVariantMap GetConsent() const { return Consent; }
        QVariantMap GetPairing() const { return Pairing; }
        bool IsAllowUnlocked() const { return bAllowUnlocked; }
        QString GetShimPath() const { return ShimPath; }
        bool IsAiNotTraining() const { return bAiNotTraining; }
        void SetAiNotTraining(bool bValue);
        bool IsSharingPlaylistNames() const { return bSharePlaylistNames; }
        void SetSharePlaylistNames(bool bValue);
        bool IsExcludingAiFromStats() const { return bExcludeAiFromStats; }
        void SetExcludeAiFromStats(bool bValue);

        /** @brief Turns MCP on (starts the pipe) or off (stops it, pairings kept). Persisted. */
        Q_INVOKABLE void setMcpEnabled(bool bEnabled);
        /** @brief Consent answer: "deny", "once" or "grant". False while locked or for a stale prompt. */
        Q_INVOKABLE bool answerConsent(const QString& Choice);
        /** @brief Pairing answer. False while locked. */
        Q_INVOKABLE bool answerPairing(bool bAllow);
        /** @brief One-step undo of an AI write by activity id. Returns an error text, empty on success. */
        Q_INVOKABLE QString undo(qulonglong ActivityId);
        /** @brief "Disconnect all AI": listener closed, pairings revoked, calls cancelled, MCP turned off. */
        Q_INVOKABLE void disconnectAll();
        /** @brief Per-client switch (also lifts a prompt-spam suspension when turned on). */
        Q_INVOKABLE void setClientEnabled(const QString& ClientId, bool bEnabled);
        /** @brief Forget a client. */
        Q_INVOKABLE void revokeClient(const QString& ClientId);
        /** @brief Setup snippet: "claude_desktop", "claude_code" or "generic". */
        Q_INVOKABLE QString configSnippet(const QString& Kind) const;
        /** @brief The sentence above a snippet. */
        Q_INVOKABLE QString configInstructions(const QString& Kind) const;
        /** @brief Copies text to the clipboard. */
        Q_INVOKABLE void copyText(const QString& Text) const;
        /** @brief Clears the security alert banner. */
        Q_INVOKABLE void dismissAlert();

        // --- Presenter entry points (any thread; they post to the GUI thread) ---
        /** @brief ConsentGate wants a dialog. */
        void PresentConsent(const ConsentPrompt& Prompt);
        /** @brief ConsentGate closed a dialog. */
        void CloseConsent(std::uint64_t PromptId);
        /** @brief A client was suspended. */
        void ClientSuspended(const QString& Name);
        /** @brief McpService wants a pairing dialog. */
        void PresentPairing(const McpPairingRequest& Request);
        /** @brief McpService closed a pairing dialog. */
        void ClosePairing(std::uint64_t RequestId);
        /** @brief A transport security event. */
        void RaiseAlert(const QString& Text);
        /** @brief Clients or connections changed. */
        void ClientsChangedLater();

    signals:
        /** Switches, running state or the alert changed. */
        void stateChanged();
        /** Clients changed. */
        void clientsChanged();
        /** Activity or grants changed. */
        void activityChanged();
        /** The consent dialog opened, changed or closed. */
        void consentChanged();
        /** The pairing dialog opened or closed. */
        void pairingChanged();
        /** The allow lock changed. */
        void lockChanged();
        /** A request is waiting while the window may be in the background (tray notice). */
        void attentionNeeded(const QString& Title, const QString& Text);

    private:
        /** Starts the button lock for a newly shown dialog. */
        void StartLock();
        /** Opens StatsService on the current identity's listening.db (again after a switch). */
        void ReopenStats();
        /** Pushes the switches into the toolset and player. */
        void ApplyOptions();

        /** Engine (not owned, may be null). */
        Engine* EngineRef = nullptr;
        /** Pool for tool calls (separate from the engine's). */
        std::unique_ptr<TaskPool> Pool;
        /** Registry. */
        std::unique_ptr<ToolRegistry> Registry;
        /** Gate. */
        std::unique_ptr<ConsentGate> Gate;
        /** Activity. */
        std::unique_ptr<AiActivityLog> Activity;
        /** Stats (may be null). */
        std::unique_ptr<StatsService> Stats;
        /** Engine-backed tool host. */
        std::unique_ptr<EngineToolHost> Host;
        /** Tools. */
        std::unique_ptr<MusicToolset> Tools;
        /** MCP service. */
        std::unique_ptr<McpService> Service;
        /** Presenter adapter (owned; forwards to this). */
        struct Presenter;
        std::unique_ptr<Presenter> PresenterImpl;

        bool bMcpEnabled = false;
        bool bAiNotTraining = true;
        bool bSharePlaylistNames = false;
        bool bExcludeAiFromStats = false;
        bool bAllowUnlocked = false;
        QString SecurityAlert;
        QString ShimPath;
        QVariantMap Consent;
        QVariantMap Pairing;
        QTimer LockTimer;
        /** Engine events (identity switches reopen the stats). */
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
