#include "app/Public/Bridge/AssistantBridge.h"

#include <QDesktopServices>
#include <QPointer>
#include <QQmlEngine>
#include <QUrl>

#ifndef Q_OS_ANDROID
#include "app/Public/Bridge/AiBridge.h"
#endif
#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Assistant/AssistantService.h"
#include "engine/Public/Assistant/RegistryAssistantTools.h"
#include "engine/Public/Assistant/SafeMarkdown.h"

namespace unsignedhx {

namespace {
    QStringList ToList(const std::vector<std::string>& Links) {
        QStringList Out;
        for (const std::string& L : Links) {
            Out << Q(L);
        }
        return Out;
    }
} // namespace

AssistantBridge::AssistantBridge(AssistantService* InService, QObject* Parent) : QObject(Parent), Service(InService) {}

AssistantBridge* AssistantBridge::create(QQmlEngine* QmlEngine, QJSEngine*) {
    Engine* E = AppContext::GetEngine();
    auto* Bridge = new AssistantBridge(E ? &E->Assistant() : nullptr);
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
#ifndef Q_OS_ANDROID
    if (E && QmlEngine) {
        // The one tool layer (ADR-0122): the `Ai` singleton owns the app's ToolRegistry and
        // ConsentGate; make sure it exists, then hand its registry to the assistant.
        AiBridge* Ai = QmlEngine->singletonInstance<AiBridge*>("YtmDesktop", "Ai");
        Bridge->AttachTools(Ai);
    }
#else
    Q_UNUSED(QmlEngine); // the tools live with the desktop-only MCP layer (ADR-0262): no tools on the phone
#endif
    return Bridge;
}

void AssistantBridge::AttachTools(AiBridge* Ai) {
#ifdef Q_OS_ANDROID
    Q_UNUSED(Ai);
#else
    const AiBridge::SharedParts Parts = AiBridge::Shared();
    if (!Service || !Ai || !Parts.Registry) {
        return;
    }
    Tools = std::make_unique<RegistryAssistantTools>(*Parts.Registry);
    Service->SetTools(Tools.get());
    SetToolsAttached(true);
    // The registry goes away with the Ai singleton: detach first so no turn can use it after.
    connect(Ai, &QObject::destroyed, this, [this] { DetachTools(); });
#endif
}

void AssistantBridge::DetachTools() {
    if (Service) {
        Service->Cancel();
        Service->SetTools(nullptr);
    }
    Tools.reset();
    SetToolsAttached(false);
}

AssistantBridge::~AssistantBridge() {
    DetachTools();
}

bool AssistantBridge::IsEnabled() const { return Service && Service->GetState().bEnabled; }
bool AssistantBridge::IsLocalOnly() const { return Service && Service->GetState().bLocalOnly; }
QString AssistantBridge::GetSelectedProvider() const { return Service ? Q(Service->GetState().SelectedProvider) : QString(); }
double AssistantBridge::GetSessionUsd() const { return Service ? Service->GetState().SessionUsd : 0.0; }
double AssistantBridge::GetMonthUsd() const { return Service ? Service->GetState().MonthUsd : 0.0; }
double AssistantBridge::GetSessionCapUsd() const { return Service ? Service->GetState().SessionCapUsd : 0.0; }
double AssistantBridge::GetMonthlyCapUsd() const { return Service ? Service->GetState().MonthlyCapUsd : 0.0; }

QVariantList AssistantBridge::GetProviders() const {
    QVariantList Out;
    if (!Service) {
        return Out;
    }
    for (const AssistantProviderView& P : Service->GetState().Providers) {
        Out.push_back(QVariantMap{{"id", Q(P.Provider.Id)},
                                  {"name", Q(P.Provider.DisplayName)},
                                  {"baseUrl", Q(P.Provider.BaseUrl)},
                                  {"defaultBaseUrl", Q(P.Provider.DefaultBaseUrl)},
                                  {"model", Q(P.Provider.Model)},
                                  {"needsKey", P.Provider.bNeedsKey},
                                  {"hasKey", P.bHasKey},
                                  {"consented", P.bConsented},
                                  {"custom", P.bCustomEndpoint},
                                  {"local", P.bLocal},
                                  {"retentionUrl", Q(P.Provider.RetentionPolicyUrl)}});
    }
    return Out;
}

void AssistantBridge::setEnabled(const bool bOn) {
    if (!Service) {
        return;
    }
    Service->SetEnabled(bOn);
    emit stateChanged();
}

void AssistantBridge::setLocalOnly(const bool bOn) {
    if (!Service) {
        return;
    }
    Service->SetLocalOnly(bOn);
    emit stateChanged();
}

QString AssistantBridge::selectProvider(const QString& Id) {
    if (!Service) {
        return tr("The assistant is unavailable");
    }
    const Result<void> R = Service->SelectProvider(S(Id));
    emit stateChanged();
    return R ? QString() : Q(R.error().Message);
}

QString AssistantBridge::setEndpoint(const QString& Id, const QString& BaseUrl, const QString& Model) {
    if (!Service) {
        return tr("The assistant is unavailable");
    }
    const Result<void> R = Service->SetProviderEndpoint(S(Id), S(BaseUrl.trimmed()), S(Model.trimmed()));
    emit stateChanged();
    return R ? QString() : Q(R.error().Message);
}

QString AssistantBridge::saveKey(const QString& Id, const QString& Key) {
    if (!Service) {
        return tr("The assistant is unavailable");
    }
    std::string Secret = S(Key);
    const Result<void> R = Service->SaveKey(S(Id), Secret);
    ApiKeyStore::WipeSecret(Secret);
    emit stateChanged();
    return R ? QString() : Q(R.error().Message);
}

void AssistantBridge::removeKey(const QString& Id) {
    if (!Service) {
        return;
    }
    (void)Service->RemoveKey(S(Id));
    emit stateChanged();
}

QString AssistantBridge::disclosure(const QString& Id) const {
    return Service ? Q(Service->GetDisclosure(S(Id))) : QString();
}

void AssistantBridge::setConsent(const QString& Id, const bool bConsented) {
    if (!Service) {
        return;
    }
    (void)Service->SetConsent(S(Id), bConsented);
    emit stateChanged();
}

void AssistantBridge::setCaps(const double SessionUsd, const double MonthlyUsd) {
    if (!Service) {
        return;
    }
    Service->SetSpendCaps(SessionUsd, MonthlyUsd);
    emit stateChanged();
}

void AssistantBridge::SetToolsAttached(const bool bAttached) {
    bToolsAttached = bAttached;
    emit stateChanged();
}

void AssistantBridge::Append(const QString& Role, const std::string& Raw, const bool bError) {
    // User text is shown as plain text too (escaped), so pasted markup never renders.
    const SafeRendering R = SafeMarkdown::Render(Raw, Role == QLatin1String("assistant") ? SafeMarkdown::DefaultLinkHosts() : std::vector<std::string>{});
    Messages.push_back(QVariantMap{{"role", Role}, {"styled", Q(R.StyledText)}, {"plain", Q(R.PlainText)}, {"error", bError},
                                   {"hiddenCharacters", static_cast<int>(R.RemovedInvisible)}});
    MessageLinks.push_back(ToList(R.Links));
}

void AssistantBridge::send(const QString& Text) {
    if (!Service || bBusy || Text.trimmed().isEmpty()) {
        return;
    }
    Append(QStringLiteral("user"), S(Text), false);
    bBusy = true;
    StreamingRaw.clear();
    Streaming.clear();
    StreamingLinks.clear();
    emit conversationChanged();
    const QPointer<QObject> Self(this);
    Service->Send(
        S(Text),
        [Self, this](const AssistantTurnEvent& E) {
            PostToGui(Self, [this, E] {
                switch (E.Type) {
                    case AssistantTurnEvent::Kind::TextDelta: {
                        StreamingRaw += E.Text;
                        const SafeRendering R = SafeMarkdown::Render(StreamingRaw);
                        Streaming = Q(R.StyledText);
                        StreamingLinks = ToList(R.Links);
                        break;
                    }
                    case AssistantTurnEvent::Kind::ToolStarted:
                        // The answer so far becomes a message; the tool step is shown on its own line.
                        if (!StreamingRaw.empty()) {
                            Append(QStringLiteral("assistant"), StreamingRaw, false);
                            StreamingRaw.clear();
                            Streaming.clear();
                            StreamingLinks.clear();
                        }
                        Append(QStringLiteral("tool"), "Using " + E.Text, false);
                        break;
                    case AssistantTurnEvent::Kind::ToolFinished:
                        if (E.bIsError) {
                            Append(QStringLiteral("tool"), E.Text + " didn't go through", true);
                        }
                        break;
                    case AssistantTurnEvent::Kind::Notice:
                        Append(QStringLiteral("notice"), E.Text, false);
                        break;
                }
                emit conversationChanged();
            });
        },
        [Self, this](Result<AssistantTurnOutcome> Outcome) {
            const bool bOk = Outcome.has_value();
            const std::string Problem = bOk ? std::string() : Outcome.error().Message;
            PostToGui(Self, [this, bOk, Problem] {
                if (!StreamingRaw.empty()) {
                    Append(QStringLiteral("assistant"), StreamingRaw, false);
                }
                StreamingRaw.clear();
                Streaming.clear();
                StreamingLinks.clear();
                if (!bOk) {
                    Append(QStringLiteral("notice"), Problem == "stopped" ? std::string("Stopped.") : Problem, Problem != "stopped");
                }
                bBusy = false;
                emit conversationChanged();
                emit stateChanged(); // spend meters
            });
        });
}

void AssistantBridge::cancel() {
    if (Service) {
        Service->Cancel();
    }
}

void AssistantBridge::reset() {
    if (!Service) {
        return;
    }
    Service->ResetConversation();
    Messages.clear();
    MessageLinks.clear();
    emit conversationChanged();
}

QString AssistantBridge::linkTarget(const int Index, const QString& Href) const {
    if (!Href.startsWith(QLatin1String("link:"))) {
        return {};
    }
    bool bOk = false;
    const int N = Href.mid(5).toInt(&bOk);
    const QStringList* Links = Index < 0 ? &StreamingLinks : (Index < MessageLinks.size() ? &MessageLinks[Index] : nullptr);
    if (!bOk || !Links || N < 0 || N >= Links->size()) {
        return {};
    }
    return Links->at(N);
}

bool AssistantBridge::openLink(const QString& Url) const {
    // Re-check: only allowlisted https hosts, whatever QML passes.
    if (!SafeMarkdown::IsClickable(S(Url), SafeMarkdown::DefaultLinkHosts())) {
        return false;
    }
    return QDesktopServices::openUrl(QUrl(Url, QUrl::StrictMode)); // ExternalUrlGuard sees this too
}

} // namespace unsignedhx
