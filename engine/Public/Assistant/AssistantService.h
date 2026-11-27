#pragma once
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Assistant/ApiKeyStore.h"
#include "engine/Public/Assistant/AssistantSession.h"
#include "engine/Public/Assistant/AssistantTypes.h"
#include "engine/Public/Assistant/SpendLedger.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {
    /** @brief One provider as the settings UI sees it. Never contains a key. */
    struct AssistantProviderView {
        /** Provider (URL, model, retention link). */
        AssistantProvider Provider;
        /** A key is stored (the key itself never leaves the engine). */
        bool bHasKey = false;
        /** The user accepted this provider's data disclosure (current version). */
        bool bConsented = false;
        /** BaseUrl differs from the preset: the UI shows the custom-endpoint warning. */
        bool bCustomEndpoint = false;
        /** The endpoint is this computer (loopback). */
        bool bLocal = false;
    };

    /** @brief The assistant's settings and meters for the UI. */
    struct AssistantState {
        /** Master switch (off by default, AI_AND_MCP "Defaults"). */
        bool bEnabled = false;
        /** Local-only mode: loopback endpoints only. */
        bool bLocalOnly = false;
        /** Selected provider id (empty = none). */
        std::string SelectedProvider;
        /** Every provider. */
        std::vector<AssistantProviderView> Providers;
        /** Spent this session / this month (USD). */
        double SessionUsd = 0.0;
        double MonthUsd = 0.0;
        /** Caps (USD). */
        double SessionCapUsd = 1.0;
        double MonthlyCapUsd = 10.0;
        /** A turn is running. */
        bool bBusy = false;
    };

    /**
     * @brief The built-in assistant behind the Engine API (plan 13.7): settings, per-provider data
     *        consent, keys, spend caps, and one conversation, run on its own one-thread pool with its
     *        own HttpClient (AI_AND_MCP §3 "the engine's curl HttpClient on its own pool").
     *
     * Gates checked before anything is sent: assistant enabled; a provider selected; that
     * provider's data consent given at the current DisclosureVersion; its endpoint allowed (https,
     * or http to a literal loopback IP; loopback only in local-only mode); a key stored when it
     * needs one; spend caps. The conversation is in memory only (transcripts are not stored).
     *
     * State lives in `<DataDir>/assistant/`: `config.json` (choices, consents, caps; no secrets),
     * `<provider>.key` (DPAPI), `spend.json`. That folder is never put in diagnostic bundles.
     *
     * Tools: SetTools() hands it the shared tool layer (RegistryAssistantTools over the app's one
     * ToolRegistry). Without it the assistant only chats.
     *
     * @note Thread-safe. Completions run on the assistant's worker thread.
     */
    class AssistantService {
    public:
        /** @brief Bumped whenever the disclosure text changes: every provider must be consented again. */
        static constexpr int DisclosureVersion = 1;

        /**
         * @param InDirectory `<DataDir>/assistant`.
         * @param InKeyProtection Key-file protection (TPM over DPAPI by default; tests may turn the TPM off).
         */
        explicit AssistantService(std::filesystem::path InDirectory, SecretProtectorOptions InKeyProtection = {});
        ~AssistantService();
        AssistantService(const AssistantService&) = delete;
        AssistantService& operator=(const AssistantService&) = delete;

        // --- Settings (cheap, any thread) ---
        /** @brief Current settings and meters. */
        AssistantState GetState() const;
        /** @brief Master switch. Turning it off cancels a running turn and forgets the conversation. */
        void SetEnabled(bool bEnabled);
        /** @brief Local-only mode. */
        void SetLocalOnly(bool bLocalOnly);
        /** @brief Selects the provider (resets the conversation). */
        Result<void> SelectProvider(const std::string& ProviderId);
        /**
         * @brief Changes a provider's endpoint and model. The URL is checked (CheckAssistantEndpoint).
         * @param BaseUrl Empty = the preset's.
         * @param Model Model id (1..128 of [A-Za-z0-9._:/-]).
         */
        Result<void> SetProviderEndpoint(const std::string& ProviderId, const std::string& BaseUrl, const std::string& Model);
        /** @brief Stores a key (DPAPI). The caller should drop its copy right after. */
        Result<void> SaveKey(const std::string& ProviderId, const std::string& Key);
        /** @brief Deletes a key. */
        Result<void> RemoveKey(const std::string& ProviderId);
        /** @brief What is sent to this provider and where its retention policy is: the consent screen text. */
        std::string GetDisclosure(const std::string& ProviderId) const;
        /** @brief Records (or withdraws) the user's consent for one provider. */
        Result<void> SetConsent(const std::string& ProviderId, bool bConsented);
        /** @brief Spend caps (USD, clamped 0..1000). */
        void SetSpendCaps(double SessionCapUsd, double MonthlyCapUsd);
        /** @brief The shared tool layer (not owned; null = chat only). */
        void SetTools(const IAssistantTools* InTools);

        // --- Conversation (async) ---
        /**
         * @brief Sends a user message and runs the turn on the assistant's worker.
         * @param OnEvent Streaming text, tool activity, notices (worker thread).
         * @param Done The outcome (worker thread).
         */
        void Send(const std::string& UserText, AssistantSession::EventFn OnEvent, std::function<void(Result<AssistantTurnOutcome>)> Done);
        /**
         * @brief One tool-less request for the Liner Notes narrative: Instruction is app-written,
         *        Data (local stats) is quoted as untrusted data. Same gates as Send().
         */
        void Narrate(const std::string& Instruction, const nlohmann::json& Data, std::function<void(Result<std::string>)> Done);
        /** @brief Stops the running turn (the panel's stop button). */
        void Cancel();
        /** @brief Forgets the conversation. */
        void ResetConversation();

        /** @brief Replaces the HTTP transport (tests: a fake provider on loopback still uses a real HttpClient). */
        void SetTransportForTests(AssistantSession::SendFn InSend);

    private:
        /** Persisted choices. Caller holds Mutex. */
        void SaveConfig() const;
        /** Reads config.json. Caller holds Mutex. */
        void LoadConfig();
        /** Finds a provider by id. Caller holds Mutex. */
        AssistantProvider* FindProvider(const std::string& Id);
        /** Checks every gate and builds the session for the selected provider. Caller holds Mutex. */
        Result<void> PrepareSession();

        /** `<DataDir>/assistant`. */
        std::filesystem::path Directory;
        /** Keys. */
        ApiKeyStore Keys;
        /** Spend meter. */
        mutable SpendLedger Ledger;
        /** The assistant's own HTTP client (separate pool of handles). */
        HttpClient Http;
        /** Transport (Http.Send unless a test replaced it). */
        AssistantSession::SendFn Transport;

        /** Guards everything below. */
        mutable std::mutex Mutex;
        /** Providers (presets with the user's endpoint/model). */
        std::vector<AssistantProvider> Providers;
        /** Consent version per provider id (0 = none). */
        std::map<std::string, int> Consents;
        /** Master switch. */
        bool bEnabled = false;
        /** Local-only mode. */
        bool bLocalOnly = false;
        /** Selected provider. */
        std::string Selected;
        /** Shared tools (not owned). */
        const IAssistantTools* Tools = nullptr;
        /** The conversation (rebuilt when the provider changes; a running turn holds its own reference). */
        std::shared_ptr<AssistantSession> Session;
        /** Cancels the running turn. */
        std::stop_source CurrentStop;
        /** A turn is running. */
        std::atomic<bool> bBusy{false};

        /** Last: joined first, so queued turns never outlive the members they use. */
        TaskPool Pool{1};
    };
} // namespace unsignedhx
