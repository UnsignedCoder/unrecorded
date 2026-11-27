#pragma once

#include <memory>

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {

    class AssistantService;
    class AiBridge;
    class IAssistantTools;

    /**
     * @brief The built-in assistant for QML (plan 13.7): QML singleton `Assistant`.
     *
     * A thin view over AssistantService. Rules it keeps:
     * - **keys go one way**: saveKey() hands what the user typed to the engine (DPAPI/TPM) and
     *   never reads it back; QML only sees `hasKey`
     * - **rendering**: model text reaches QML only as SafeMarkdown output (`styled`, escaped
     *   StyledText with `link:N` hrefs, and `plain`); QML must use `Text.StyledText` with it,
     *   never RichText or Markdown (RichText/MarkdownText would load `<img>` URLs)
     * - **links**: linkTarget() resolves `link:N` to an allowlisted https URL for the
     *   confirmation dialog (which shows it in full); openLink() re-checks it and goes through
     *   ExternalUrlGuard
     * - nothing is stored: the conversation lives in memory (`messages`)
     *
     * @note GUI thread only; service completions are posted back with PostToGui.
     */
    class AssistantBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Assistant)
        QML_SINGLETON
        /** The assistant is available (an engine exists). */
        Q_PROPERTY(bool available READ IsAvailable CONSTANT)
        /** Master switch (off by default). */
        Q_PROPERTY(bool enabled READ IsEnabled NOTIFY stateChanged)
        /** Local-only mode. */
        Q_PROPERTY(bool localOnly READ IsLocalOnly NOTIFY stateChanged)
        /** Selected provider id. */
        Q_PROPERTY(QString selectedProvider READ GetSelectedProvider NOTIFY stateChanged)
        /** [{id, name, baseUrl, defaultBaseUrl, model, hasKey, needsKey, consented, custom, local, retentionUrl}]. No keys. */
        Q_PROPERTY(QVariantList providers READ GetProviders NOTIFY stateChanged)
        /** Spend meters and caps (USD). */
        Q_PROPERTY(double sessionUsd READ GetSessionUsd NOTIFY stateChanged)
        Q_PROPERTY(double monthUsd READ GetMonthUsd NOTIFY stateChanged)
        Q_PROPERTY(double sessionCapUsd READ GetSessionCapUsd NOTIFY stateChanged)
        Q_PROPERTY(double monthlyCapUsd READ GetMonthlyCapUsd NOTIFY stateChanged)
        /** A turn is running. */
        Q_PROPERTY(bool busy READ IsBusy NOTIFY conversationChanged)
        /** [{role: "user"|"assistant"|"notice"|"tool", styled, plain, error}]: rendered, never raw. */
        Q_PROPERTY(QVariantList messages READ GetMessages NOTIFY conversationChanged)
        /** The answer being streamed (SafeMarkdown styled text), empty when idle. */
        Q_PROPERTY(QString streaming READ GetStreaming NOTIFY conversationChanged)
        /** The assistant can call the app's tools (the shared ToolRegistry is attached). */
        Q_PROPERTY(bool toolsAttached READ AreToolsAttached NOTIFY stateChanged)

    public:
        /** @param InService The engine's assistant (null in QML tests: everything reports unavailable). */
        explicit AssistantBridge(AssistantService* InService, QObject* Parent = nullptr);
        /** @brief Detaches the tools (cancelling a running turn) before the service outlives us. */
        ~AssistantBridge() override;
        /** @brief QML singleton factory (uses AppContext's engine; attaches the `Ai` singleton's registry). */
        static AssistantBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        /**
         * @brief Gives the assistant the shared ToolRegistry owned by the `Ai` singleton (AiBridge),
         *        so its writes meet the same ConsentGate as external clients. No-op without a registry.
         */
        void AttachTools(AiBridge* Ai);
        /** @brief Removes the tools (the registry is going away), cancelling any running turn. */
        void DetachTools();

        bool IsAvailable() const { return Service != nullptr; }
        bool IsEnabled() const;
        bool IsLocalOnly() const;
        QString GetSelectedProvider() const;
        QVariantList GetProviders() const;
        double GetSessionUsd() const;
        double GetMonthUsd() const;
        double GetSessionCapUsd() const;
        double GetMonthlyCapUsd() const;
        bool IsBusy() const { return bBusy; }
        QVariantList GetMessages() const { return Messages; }
        QString GetStreaming() const { return Streaming; }
        bool AreToolsAttached() const { return bToolsAttached; }

        /** @brief Master switch. */
        Q_INVOKABLE void setEnabled(bool bOn);
        /** @brief Local-only mode. */
        Q_INVOKABLE void setLocalOnly(bool bOn);
        /** @brief Selects a provider; returns an error message or "". */
        Q_INVOKABLE QString selectProvider(const QString& Id);
        /** @brief Sets a provider's address and model; returns an error message or "". */
        Q_INVOKABLE QString setEndpoint(const QString& Id, const QString& BaseUrl, const QString& Model);
        /** @brief Stores a key (the field should be cleared right after); returns an error message or "". */
        Q_INVOKABLE QString saveKey(const QString& Id, const QString& Key);
        /** @brief Deletes a stored key. */
        Q_INVOKABLE void removeKey(const QString& Id);
        /** @brief The consent screen's text for a provider (plain text). */
        Q_INVOKABLE QString disclosure(const QString& Id) const;
        /** @brief Records or withdraws consent. */
        Q_INVOKABLE void setConsent(const QString& Id, bool bConsented);
        /** @brief Spend caps (USD). */
        Q_INVOKABLE void setCaps(double SessionUsd, double MonthlyUsd);
        /** @brief Sends a message. */
        Q_INVOKABLE void send(const QString& Text);
        /** @brief Stops the running answer. */
        Q_INVOKABLE void cancel();
        /** @brief Clears the conversation. */
        Q_INVOKABLE void reset();
        /**
         * @brief The URL behind a `link:N` href of message Index (Index -1 = the streaming answer).
         * @return The allowlisted https URL, or "" if the href isn't one of ours.
         */
        Q_INVOKABLE QString linkTarget(int Index, const QString& Href) const;
        /** @brief Opens an allowlisted URL after the user confirmed it (re-checked here and by ExternalUrlGuard). */
        Q_INVOKABLE bool openLink(const QString& Url) const;

        /** @brief Marks whether the shared tool layer is attached (set by main()). */
        void SetToolsAttached(bool bAttached);

    signals:
        /** Settings or meters changed. */
        void stateChanged();
        /** Messages, streaming text or busy changed. */
        void conversationChanged();
        /** Something to toast. */
        void notice(const QString& Text);

    private:
        /** Appends a rendered message. */
        void Append(const QString& Role, const std::string& Raw, bool bError);

        /** Not owned. */
        AssistantService* Service = nullptr;
        /** The adapter over the shared registry (null until attached). */
        std::unique_ptr<IAssistantTools> Tools;
        /** The rendered conversation. */
        QVariantList Messages;
        /** Link tables per message (same index as Messages). */
        QList<QStringList> MessageLinks;
        /** Raw text of the streaming answer. */
        std::string StreamingRaw;
        /** Its rendering. */
        QString Streaming;
        /** Its links. */
        QStringList StreamingLinks;
        /** A turn is running. */
        bool bBusy = false;
        /** Tools attached. */
        bool bToolsAttached = false;
    };
} // namespace unsignedhx
