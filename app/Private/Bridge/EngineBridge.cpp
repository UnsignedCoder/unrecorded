#include "app/Public/Bridge/EngineBridge.h"

#include <algorithm>

#include <QGuiApplication>
#include <QQmlEngine>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Auth/PlatformLogin.h"
#ifdef _WIN32
#include "engine/Public/Platform/Win/WebView2Runtime.h"
#endif
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"

namespace unsignedhx {

EngineBridge::EngineBridge(Engine* InEngine, QObject* Parent, std::filesystem::path InSettingsFile)
    : QObject(Parent), EngineRef(InEngine), SettingsFile(std::move(InSettingsFile)) {
    if (!SettingsFile.empty()) {
        // v13: the default account (a hand-editable file: only a valid key counts).
        Settings Store;
        (void)Store.Load(SettingsFile);
        if (std::string Key = Store.Get<std::string>("account.default_key", ""); AccountDirectory::IsValidKey(Key)) {
            DefaultKey = std::move(Key);
        }
    }
    if (!EngineRef) {
        return;
    }
    // Initial state (events may have fired before we subscribed).
    bSignedIn = EngineRef->IsSignedIn();
    if (const auto Account = EngineRef->GetAccount()) {
        AccountName = Q(Account->Name);
        AccountHandle = Q(Account->Handle);
        AccountPhoto = Q(Account->PhotoUrl);
        bPremium = Account->bIsPremium;
    }
    const BackendDecision Decision = EngineRef->GetBackendDecision();
    Backend = Decision.Choice == BackendChoice::Native ? QStringLiteral("native") : QStringLiteral("fallback");
    BackendReason = Q(Decision.Reason);
    bShowFallbackBanner = Decision.bShowBanner;

    EventBus& Bus = EngineRef->Events();
    Subscriptions.push_back(Bus.Subscribe<Events::AccountChanged>([this, Self = QPointer<QObject>(this)](const Events::AccountChanged& E) {
        PostToGui(Self, [this, E] {
            bSignedIn = E.bSignedIn;
            AccountName = Q(E.Account.Name);
            AccountHandle = Q(E.Account.Handle);
            AccountPhoto = Q(E.Account.PhotoUrl);
            bPremium = E.Account.bIsPremium;
            emit accountChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::IdentityChanged>([this, Self = QPointer<QObject>(this)](const Events::IdentityChanged& E) {
        PostToGui(Self, [this, E] {
            if (!SettingsFile.empty()) {
                (void)PersistIdentity(SettingsFile, E.Identity);
            }
            for (AccountListEntry& Row : AccountRows) {
                Row.bSelected = Row.Identity == E.Identity;
            }
            emit accountsChanged();
            if (E.bDegraded && !E.Reason.empty()) {
                emit toast(Q(E.Reason));
            }
            emit identityChanged(E.bDegraded);
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::DefaultAccountUnavailable>([this, Self = QPointer<QObject>(this)](const Events::DefaultAccountUnavailable& E) {
        PostToGui(Self, [this, Name = E.OpenedName] { emit toast(DefaultUnavailableMessage(Q(Name))); });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::BackendChanged>([this, Self = QPointer<QObject>(this)](const Events::BackendChanged& E) {
        PostToGui(Self, [this, E] {
            Backend = E.Decision.Choice == BackendChoice::Native ? QStringLiteral("native") : QStringLiteral("fallback");
            BackendReason = Q(E.Decision.Reason);
            bShowFallbackBanner = E.Decision.bShowBanner;
            emit backendChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::NetworkChanged>([this, Self = QPointer<QObject>(this)](const Events::NetworkChanged& E) {
        PostToGui(Self, [this, bNow = E.bOnline] {
            if (bOnline != bNow) {
                bOnline = bNow;
                emit onlineChanged();
            }
        });
    }));
    // The event only reports changes: an app started in airplane mode is offline from the first frame.
    bOnline = EngineRef->IsOnline();
    Subscriptions.push_back(Bus.Subscribe<Events::LibraryUpdated>([this, Self = QPointer<QObject>(this)](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] {
            ++LibraryRevision;
            emit libraryChanged();
        });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::LibrarySyncProgress>([this, Self = QPointer<QObject>(this)](const Events::LibrarySyncProgress& E) {
        PostToGui(Self, [this, E] { ApplySyncProgress(E); });
    }));
    // A sync may already be running (startup, before QML created this singleton).
    if (EngineRef->IsLibrarySyncing()) {
        bSyncing = true;
        SyncStatus = tr("Syncing your library…");
    }
    // Back in the foreground after a while: pick up edits made in the browser or on the phone.
    if (auto* Gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(Gui, &QGuiApplication::applicationStateChanged, this, &EngineBridge::OnApplicationStateChanged);
    }
}

QString EngineBridge::FormatSyncStatus(const std::string& Stage, const int Done, const int Total) {
    if (Stage.empty() || Stage == "done") {
        return tr("Syncing your library…");
    }
    if (Total > 1) {
        return tr("Syncing %1 %2/%3").arg(Q(Stage)).arg(std::min(Done + 1, Total)).arg(Total);
    }
    return tr("Syncing %1…").arg(Q(Stage));
}

void EngineBridge::ApplySyncProgress(const Events::LibrarySyncProgress& E) {
    bSyncing = !E.bFinished;
    SyncStatus = E.bFinished ? QString() : FormatSyncStatus(E.Stage, E.Done, E.Total);
    SyncTrigger = E.bFinished ? QString() : QString::fromLatin1(ToString(E.Trigger));
    emit syncChanged();
    if (!E.bFinished || E.Error.empty() || !IsUserFacing(E.Trigger)) {
        return; // a background sync that failed (offline, rate-limited) retries on its own
    }
    if (!bSignedIn) {
        emit toast(tr("Sign in to sync your library"));
        return;
    }
    emit toast(tr("Library sync failed: %1").arg(Q(E.Error)));
}

void EngineBridge::OnApplicationStateChanged(const Qt::ApplicationState State) {
    if (EngineRef) {
        EngineRef->SetAppActive(State == Qt::ApplicationActive);
    }
}

EngineBridge::~EngineBridge() = default;

EngineBridge* EngineBridge::create(QQmlEngine* QmlEngine, QJSEngine*) {
    auto* Bridge = new EngineBridge(AppContext::GetEngine(), nullptr, AppContext::GetEngine() ? Paths::GetSettingsFile() : std::filesystem::path{});
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    (void)QmlEngine;
    return Bridge;
}

QString EngineBridge::GetEngineVersion() const {
    return QString::fromUtf8(EngineVersion);
}

int EngineBridge::GetApiVersion() const {
    return EngineApiVersion;
}

QString EngineBridge::GetLogsDirectory() const {
    return QString::fromStdWString(Paths::GetLogsDir().wstring());
}

void EngineBridge::signIn() { StartSignIn(false); }

void EngineBridge::addAccount() { StartSignIn(true); }

bool EngineBridge::CanImportCookies() const {
#if defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

void EngineBridge::importCookies() {
#if defined(__ANDROID__)
    if (!EngineRef) {
        return;
    }
    PlatformLogin::Get().RequestCookiesFileNext(); // the next sign-in opens the picker (ADR-0347)
    StartSignIn(false);
#endif
}

void EngineBridge::StartSignIn(const bool bAddAccount) {
    if (!EngineRef) {
        return;
    }
    EngineRef->SignIn([this, Self = QPointer<QObject>(this)](Result<AccountInfo> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Code = R ? ErrorCode::None : R.error().Code, Message = R ? R->Name : R.error().Message] {
            if (bOk) {
                emit signInFinished(true, Q(Message));
            } else {
                ReportSignInFailure(Code, Q(Message));
            }
        });
    }, bAddAccount);
}

void EngineBridge::signOut() {
    if (!EngineRef) {
        return;
    }
    EngineRef->SignOut([this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Sign-out failed: %1").arg(Q(M))); });
        }
    });
}

QVariantList EngineBridge::GetAccounts() const {
    QVariantList Out;
    for (const AccountListEntry& Row : AccountRows) {
        Out.push_back(QVariantMap{
            {"name", Q(Row.Name)},
            {"handle", Q(Row.Handle)},
            {"byline", Q(Row.Byline)},
            {"photo", Q(Row.PhotoUrl)},
            {"selected", Row.bSelected},
            {"brand", Row.Identity.IsBrand()},
            {"hasChannel", Row.bHasChannel},
            {"disabled", Row.bDisabled},
            {"authUser", Row.Identity.AuthUser},
            {"isDefault", !DefaultKey.empty() && Row.AccountKey == DefaultKey},
            {"canBeDefault", AccountDirectory::IsValidKey(Row.AccountKey) && !Row.bRemoved},
            {"removed", Row.bRemoved},
            {"canRemove", AccountDirectory::IsValidKey(Row.AccountKey) && !Row.bSelected},
        });
    }
    return Out;
}

QString EngineBridge::GetDefaultAccountName() const {
    if (DefaultKey.empty()) {
        return {};
    }
    const auto It = std::ranges::find_if(AccountRows, [this](const AccountListEntry& Row) { return Row.AccountKey == DefaultKey; });
    return It == AccountRows.end() ? QString() : Q(It->Name);
}

QString EngineBridge::DefaultUnavailableMessage(const QString& OpenedName) {
    if (OpenedName.isEmpty()) {
        return tr("Your default account isn't signed in, so Unrecorded opened another account.");
    }
    return tr("Your default account isn't signed in, so Unrecorded opened %1.").arg(OpenedName);
}

bool EngineBridge::PersistDefaultAccount(const std::filesystem::path& File, const std::string& Key) {
    if (!Key.empty() && !AccountDirectory::IsValidKey(Key)) {
        return false;
    }
    Settings Store;
    (void)Store.Load(File); // re-read first: other bridges write the same file
    Store.Set("account.default_key", Key); // a hash of the account's ids, never the ids themselves
    return Store.Save().has_value();
}

void EngineBridge::setDefaultAccount(const int Row) {
    if (Row < 0 || Row >= static_cast<int>(AccountRows.size())) {
        return;
    }
    const AccountListEntry& Target = AccountRows[static_cast<std::size_t>(Row)];
    if (!AccountDirectory::IsValidKey(Target.AccountKey) || Target.AccountKey == DefaultKey) {
        return;
    }
    if (!SettingsFile.empty() && !PersistDefaultAccount(SettingsFile, Target.AccountKey)) {
        emit toast(tr("Couldn't save the default account"));
        return;
    }
    DefaultKey = Target.AccountKey;
    emit accountsChanged();
    emit toast(tr("%1 is now your default account").arg(Q(Target.Name)));
}

void EngineBridge::clearDefaultAccount() {
    if (DefaultKey.empty()) {
        return;
    }
    if (!SettingsFile.empty() && !PersistDefaultAccount(SettingsFile, {})) {
        emit toast(tr("Couldn't save the default account"));
        return;
    }
    DefaultKey.clear();
    emit accountsChanged();
    emit toast(tr("No default account: Unrecorded opens the account you used last"));
}

void EngineBridge::removeAccount(const int Row) {
    if (!EngineRef || bSwitchingAccount || Row < 0 || Row >= static_cast<int>(AccountRows.size())) {
        return;
    }
    const AccountListEntry& Target = AccountRows[static_cast<std::size_t>(Row)];
    if (Target.bSelected || Target.bRemoved || !AccountDirectory::IsValidKey(Target.AccountKey)) {
        return;
    }
    if (Target.AccountKey == DefaultKey) {
        // The default can't be an account Unrecorded never opens.
        if (!SettingsFile.empty() && !PersistDefaultAccount(SettingsFile, {})) {
            emit toast(tr("Couldn't save the default account"));
            return;
        }
        DefaultKey.clear();
    }
    EngineRef->RemoveAccount(Target.AccountKey, [this, Self = QPointer<QObject>(this), Name = Target.Name](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Name, Message = R ? std::string() : R.error().Message] {
            emit toast(bOk ? tr("Removed %1 from Unrecorded").arg(Q(Name)) : tr("Couldn't remove the account: %1").arg(Q(Message)));
            refreshAccounts();
        });
    });
}

void EngineBridge::restoreAccount(const int Row) {
    if (!EngineRef || Row < 0 || Row >= static_cast<int>(AccountRows.size())) {
        return;
    }
    const AccountListEntry& Target = AccountRows[static_cast<std::size_t>(Row)];
    if (!Target.bRemoved) {
        return;
    }
    EngineRef->RestoreAccount(Target.AccountKey, [this, Self = QPointer<QObject>(this), Name = Target.Name](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Name, Message = R ? std::string() : R.error().Message] {
            emit toast(bOk ? tr("%1 is back in Unrecorded").arg(Q(Name)) : tr("Couldn't add the account back: %1").arg(Q(Message)));
            refreshAccounts();
        });
    });
}

void EngineBridge::SetAccountRows(std::vector<AccountListEntry> Rows) {
    AccountRows = std::move(Rows);
    bAccountsLoading = false;
    emit accountsChanged();
}

bool EngineBridge::PersistIdentity(const std::filesystem::path& File, const AccountIdentity& Identity) {
    Settings Store;
    (void)Store.Load(File); // re-read first: ThemeManager, SkinManager and SettingsBridge write the same file
    Store.Set("account.auth_user", Identity.AuthUser);
    Store.Set("account.page_id", Identity.PageId); // a page id is not a secret (ADR-0130); no names or emails here
    return Store.Save().has_value();
}

void EngineBridge::refreshAccounts() {
    if (!EngineRef || bAccountsLoading || !bSignedIn) {
        return;
    }
    bAccountsLoading = true;
    emit accountsChanged();
    EngineRef->ListAccounts([this, Self = QPointer<QObject>(this)](Result<std::vector<AccountListEntry>> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Rows = R ? std::move(*R) : std::vector<AccountListEntry>{}, Message = R ? std::string() : R.error().Message]() mutable {
            if (!bOk) {
                bAccountsLoading = false;
                emit accountsChanged();
                emit toast(QStringLiteral("Couldn't load your accounts: %1").arg(Q(Message)));
                return;
            }
            SetAccountRows(std::move(Rows));
        });
    });
}

void EngineBridge::switchAccount(const int Row) {
    if (!EngineRef || bSwitchingAccount || Row < 0 || Row >= static_cast<int>(AccountRows.size())) {
        return;
    }
    const AccountListEntry& Target = AccountRows[static_cast<std::size_t>(Row)];
    if (Target.bSelected || Target.bDisabled || Target.bRemoved) {
        return;
    }
    bSwitchingAccount = true;
    emit accountsChanged();
    EngineRef->SwitchIdentity(Target.Identity, [this, Self = QPointer<QObject>(this)](Result<AccountInfo> R) {
        PostToGui(Self, [this, bOk = R.has_value(), Name = R ? R->Name : std::string(), Message = R ? std::string() : R.error().Message] {
            bSwitchingAccount = false;
            emit accountsChanged();
            emit toast(bOk ? QStringLiteral("Switched to %1").arg(Q(Name)) : QStringLiteral("Couldn't switch accounts: %1").arg(Q(Message)));
            if (!bOk) {
                refreshAccounts(); // the list may have changed (that is usually why it failed)
            }
        });
    });
}

void EngineBridge::syncLibrary() {
    if (!EngineRef || bSyncing) {
        return;
    }
    bSyncing = true;
    SyncStatus = tr("Syncing your library…");
    SyncTrigger = QStringLiteral("manual");
    emit syncChanged();
    EngineRef->SyncLibrary({});
}

QVariantList EngineBridge::searchLibrary(const QString& Query, const QString& PlaylistId) const {
    QVariantList Out;
    if (!EngineRef) {
        return Out;
    }
    for (const LibraryHit& Hit : EngineRef->SearchLibrary(S(Query), S(PlaylistId))) {
        QVariantMap Row = Convert::ToVariant(Hit.Song);
        Row.insert("playlistId", Q(Hit.PlaylistId));
        Row.insert("score", Hit.Score);
        Out.push_back(Row);
    }
    return Out;
}

void EngineBridge::playTracks(const QVariantList& Tracks, const int Index, const QString& ContextTitle) {
    if (!EngineRef || Tracks.isEmpty()) {
        return;
    }
    std::vector<Track> List;
    List.reserve(static_cast<std::size_t>(Tracks.size()));
    for (const QVariant& T : Tracks) {
        List.push_back(Convert::TrackFromVariant(T.toMap()));
    }
    QueueContext Context;
    Context.Title = S(ContextTitle);
    EngineRef->PlayTracks(List, static_cast<std::size_t>(std::clamp<int>(Index, 0, static_cast<int>(List.size()) - 1)), std::move(Context));
}

void EngineBridge::playRadio(const QString& VideoId) {
    if (!EngineRef) {
        return;
    }
    EngineRef->PlayRadio(S(VideoId), [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Couldn't start radio: %1").arg(Q(M))); });
        }
    });
}

void EngineBridge::rateTrack(const QString& VideoId, const QString& Rating) {
    if (!EngineRef) {
        return;
    }
    const LikeStatus Status = Rating == QStringLiteral("like") ? LikeStatus::Like : Rating == QStringLiteral("dislike") ? LikeStatus::Dislike : LikeStatus::Indifferent;
    EngineRef->RateTrack(S(VideoId), Status, [this, Self = QPointer<QObject>(this)](Result<void> R) {
        if (!R) {
            PostToGui(Self, [this, M = R.error().Message] { emit toast(QStringLiteral("Couldn't update the rating: %1").arg(Q(M))); });
        }
    });
}

QString EngineBridge::GetWebViewMinimumVersion() const {
#ifdef _WIN32
    return QString::fromStdWString(std::wstring(WebView2Runtime::MinimumVersion));
#else
    return {}; // the phone signs in through the system WebView (LoginActivity, 14.4)
#endif
}

void EngineBridge::ReportSignInFailure(const ErrorCode Code, const QString& Message) {
    if (Code == ErrorCode::WebViewOutdated) {
        emit webViewOutdated(GetWebViewMinimumVersion(), Message);
        return;
    }
    if (Code == ErrorCode::Cancelled) {
        return; // the user closed the window: not an error worth a toast
    }
    emit signInFinished(false, Message);
}

QString EngineBridge::artUrl(const QString& Url, const int SizePx) const {
    return ThumbnailImageProvider::SourceFor(Url, SizePx);
}

QString EngineBridge::artSource(const QString& Url, const int SizePx) const {
    return ArtMemoryProvider::SourceFor(Url, SizePx);
}

bool EngineBridge::isPlayable(const QString& VideoId) const {
    return !EngineRef || EngineRef->Playback().IsPlayable(S(VideoId));
}

} // namespace unsignedhx
