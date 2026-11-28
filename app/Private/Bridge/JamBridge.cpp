#include "app/Public/Bridge/JamBridge.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QPointer>
#include <QQmlEngine>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"

using namespace unsignedhx;

namespace {
    QVariantMap ItemToVariant(const JamQueueItem& Item, const QString& AddedBy) {
        return {{QStringLiteral("itemId"), Q(Item.ItemId)},
                {QStringLiteral("videoId"), Q(Item.Track.VideoId)},
                {QStringLiteral("title"), Q(Item.Track.Title)},
                {QStringLiteral("artist"), Q(Item.Track.Artist)},
                {QStringLiteral("thumbnail"), Q(Item.Track.ThumbnailUrl)},
                {QStringLiteral("durationMs"), static_cast<double>(Item.Track.DurationMs)},
                {QStringLiteral("addedBy"), AddedBy}};
    }

    QVariantMap ChatToVariant(const JamChatMessage& M, const std::string& SelfId) {
        return {{QStringLiteral("id"), Q(M.MessageId)},
                {QStringLiteral("name"), Q(M.DisplayName)},
                {QStringLiteral("text"), Q(M.Text)},
                {QStringLiteral("isSelf"), M.ParticipantId == SelfId}};
    }
} // namespace

JamBridge::JamBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    if (!EngineRef) {
        return;
    }
    const QPointer<QObject> Self(this);
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::JamChanged>([this, Self](const Events::JamChanged& E) {
        PostToGui(Self, [this, S = E.Snapshot] { ApplySnapshot(S); });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::JamChat>([this, Self](const Events::JamChat& E) {
        PostToGui(Self, [this, M = E.Message] {
            Chat.push_back(ChatToVariant(M, Snap.SelfId));
            while (Chat.size() > 50) {
                Chat.removeFirst();
            }
            emit chatChanged();
        });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::JamReactions>([this, Self](const Events::JamReactions& E) {
        PostToGui(Self, [this, R = E.Reactions] {
            for (const JamReaction& One : R) {
                emit reaction(Q(One.Emoji), One.Count);
            }
        });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::JamNoticeRaised>([this, Self](const Events::JamNoticeRaised& E) {
        PostToGui(Self, [this, Text = Q(E.Notice.Text)] { emit toast(Text); });
    }));
}

JamBridge::~JamBridge() = default;

JamBridge* JamBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new JamBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

QString JamBridge::validateJoinInput(const QString& Text) {
    if (Result<std::string> Token = JamLink::ParseJoinInput(S(Text)); !Token) {
        return Q(Token.error().Message);
    }
    return {};
}

void JamBridge::ApplySnapshot(const JamClientSnapshot& Snapshot) {
    const bool bRoomChanged = Snapshot.Room.SessionId != Snap.Room.SessionId;
    const bool bHadRoom = Snap.bHasRoom;
    Snap = Snapshot;
    // The chat backfill comes with each snapshot (join, resync); live lines arrive as JamChat.
    if (bRoomChanged || !bHadRoom || Chat.size() < static_cast<qsizetype>(Snap.Room.RecentChat.size())) {
        Chat.clear();
        for (const JamChatMessage& M : Snap.Room.RecentChat) {
            Chat.push_back(ChatToVariant(M, Snap.SelfId));
        }
        emit chatChanged();
    }
    emit changed();
}

JamServerPlan JamBridge::ServerPlan(const bool bJoin) const {
    Settings Store;
    (void)Store.Load(Paths::GetSettingsFile());
    const std::string Custom = Store.Get<std::string>("jam.server_url", "");
    const std::string Choice = JamServers::EffectiveChoice(Store.Get<std::string>("jam.server", ""), Custom);
    // ADR-0190: an optional pinned key for a custom server. A stored value that doesn't parse
    // (SettingsBridge refuses those) pins nothing: the server line then says "unverified".
    std::vector<std::string> Keys;
    if (Result<std::vector<std::string>> Parsed = JamServerAuth::ParsePinnedKeys(Store.Get<std::string>("jam.server_key", "")); Parsed) {
        Keys = std::move(*Parsed);
    } else {
        YTM_LOG(LogJam, Warning, "jam.server_key is not a valid key; the custom server stays unverified");
    }
    return bJoin ? JamServers::PlanJoin(Choice, Custom, Keys) : JamServers::PlanCreate(Choice, Custom, Keys);
}

QString JamBridge::NameOf(const std::string& ParticipantId) const {
    for (const JamParticipant& One : Snap.Room.Participants) {
        if (One.ParticipantId == ParticipantId) {
            return Q(One.DisplayName);
        }
    }
    return ParticipantId == Snap.SelfId ? tr("You") : tr("Someone who left");
}

void JamBridge::start(const QString& RoomName) {
    if (!EngineRef) {
        return;
    }
    JamServerPlan Plan = ServerPlan(false);
    if (Plan.Servers.empty()) {
        emit toast(tr("Set a Jam server in Settings first"));
        return;
    }
    EngineRef->Jam().Create(std::move(Plan), S(RoomName.left(80)));
}

void JamBridge::join(const QString& LinkOrToken) {
    if (!EngineRef) {
        return;
    }
    JamServerPlan Plan = ServerPlan(true);
    if (Plan.Servers.empty()) {
        emit toast(tr("Set a Jam server in Settings first"));
        return;
    }
    if (const QString Why = validateJoinInput(LinkOrToken); !Why.isEmpty()) {
        emit toast(Why);
        return;
    }
    EngineRef->Jam().Join(std::move(Plan), S(LinkOrToken.trimmed()));
}

void JamBridge::leave() {
    if (EngineRef) {
        EngineRef->Jam().Leave();
    }
}

void JamBridge::addTracks(const QVariantList& Tracks) {
    if (!EngineRef) {
        return;
    }
    int Added = 0;
    for (const QVariant& T : Tracks) {
        const Track Song = Convert::TrackFromVariant(T.toMap());
        if (Song.VideoId.size() == 11) {
            EngineRef->JamAddTrack(Song);
            ++Added;
        }
    }
    if (Added > 0) {
        emit toast(Added == 1 ? tr("Added to the Jam") : tr("Added %1 songs to the Jam").arg(Added));
    }
}

void JamBridge::sendChat(const QString& Text) {
    const QString Clean = Text.trimmed().left(500);
    if (EngineRef && !Clean.isEmpty()) {
        EngineRef->Jam().SendChat(S(Clean));
    }
}

void JamBridge::react(const QString& Emoji) {
    if (EngineRef && GetReactionSet().contains(Emoji)) {
        EngineRef->Jam().React(S(Emoji));
    }
}

void JamBridge::play() {
    if (EngineRef) {
        EngineRef->Jam().Play();
    }
}

void JamBridge::pause() {
    if (EngineRef) {
        EngineRef->Jam().Pause();
    }
}

void JamBridge::skip() {
    if (EngineRef) {
        EngineRef->Jam().Skip();
    }
}

void JamBridge::removeItem(const QString& ItemId) {
    if (EngineRef) {
        EngineRef->Jam().RemoveFromQueue(S(ItemId));
    }
}

void JamBridge::kick(const QString& ParticipantId) {
    if (EngineRef) {
        EngineRef->Jam().Kick(S(ParticipantId));
    }
}

void JamBridge::transferHost(const QString& ParticipantId) {
    if (EngineRef) {
        EngineRef->Jam().TransferHost(S(ParticipantId));
    }
}

void JamBridge::rotateLink() {
    if (EngineRef) {
        EngineRef->Jam().RotateJoinLink();
    }
}

void JamBridge::copyLink() {
    const QString Link = GetShareLink();
    if (Link.isEmpty() || !qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        return;
    }
    QGuiApplication::clipboard()->setText(Link);
    emit toast(tr("Jam link copied"));
}

bool JamBridge::IsActive() const {
    return Snap.Connection == JamConnectionState::Connecting || Snap.Connection == JamConnectionState::Connected || Snap.Connection == JamConnectionState::Reconnecting;
}

QString JamBridge::GetConnection() const {
    switch (Snap.Connection) {
        case JamConnectionState::Idle: return QStringLiteral("idle");
        case JamConnectionState::Connecting: return QStringLiteral("connecting");
        case JamConnectionState::Connected: return QStringLiteral("connected");
        case JamConnectionState::Reconnecting: return QStringLiteral("reconnecting");
        case JamConnectionState::Ended: return QStringLiteral("ended");
    }
    return QStringLiteral("idle");
}

QString JamBridge::GetRoomName() const { return Q(Snap.Room.Name); }

QString JamBridge::GetShareLink() const { return Q(Snap.ShareLink); }

QVariantList JamBridge::GetParticipants() const {
    QVariantList Out;
    for (const JamParticipant& P : Snap.Room.Participants) {
        const QVariantMap Row = {{QStringLiteral("id"), Q(P.ParticipantId)},
                                 {QStringLiteral("name"), Q(P.DisplayName)},
                                 {QStringLiteral("avatar"), Q(P.AvatarUrl)},
                                 {QStringLiteral("channelId"), Q(P.ChannelId)},
                                 {QStringLiteral("isHost"), P.ParticipantId == Snap.Room.HostId},
                                 {QStringLiteral("isSelf"), P.ParticipantId == Snap.SelfId}};
        if (P.ParticipantId == Snap.Room.HostId) {
            Out.prepend(Row);
        } else {
            Out.push_back(Row);
        }
    }
    return Out;
}

QVariantMap JamBridge::GetNowPlaying() const {
    if (!Snap.Room.NowPlaying) {
        return {};
    }
    QVariantMap Out = ItemToVariant(*Snap.Room.NowPlaying, NameOf(Snap.Room.NowPlaying->AddedBy));
    Out.insert(QStringLiteral("playing"), Snap.Room.Playback.Status == JamPlaybackStatus::Playing);
    return Out;
}

QVariantList JamBridge::GetQueue() const {
    QVariantList Out;
    for (const JamQueueItem& Item : Snap.Room.Queue) {
        Out.push_back(ItemToVariant(Item, NameOf(Item.AddedBy)));
    }
    return Out;
}

QString JamBridge::GetSyncState() const {
    switch (Snap.Sync.State) {
        case JamSyncState::Idle: return QStringLiteral("idle");
        case JamSyncState::Loading: return QStringLiteral("loading");
        case JamSyncState::Waiting: return QStringLiteral("waiting");
        case JamSyncState::InSync: return QStringLiteral("in-sync");
        case JamSyncState::Correcting: return QStringLiteral("correcting");
        case JamSyncState::Seeking: return QStringLiteral("seeking");
        case JamSyncState::Unavailable: return QStringLiteral("unavailable");
        case JamSyncState::OpenLoop: return QStringLiteral("open-loop");
        case JamSyncState::Resyncing: return QStringLiteral("resyncing");
    }
    return QStringLiteral("idle");
}

QString JamBridge::GetEndReason() const { return Q(Snap.EndReason); }

QString JamBridge::GetServerLabel() const { return Q(Snap.ServerLabel.empty() ? Snap.ServerUrl : Snap.ServerLabel); }

QString JamBridge::GetServerTrust() const {
    switch (Snap.ServerTrust) {
        case JamServerTrustState::None: return {};
        case JamServerTrustState::Unverified: return QStringLiteral("unverified");
        case JamServerTrustState::Verifying: return QStringLiteral("verifying");
        case JamServerTrustState::Verified: return QStringLiteral("verified");
    }
    return {};
}

QString JamBridge::GetServerKeyFingerprint() const { return Q(Snap.ServerKeyFingerprint); }

QStringList JamBridge::GetReactionSet() const {
    QStringList Out;
    for (const std::string& E : JamReactionEmoji()) {
        Out.push_back(Q(E));
    }
    return Out;
}
