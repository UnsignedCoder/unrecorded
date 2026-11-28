#include "app/Public/Bridge/ConnectBridge.h"

#include <QDateTime>
#include <QPointer>
#include <QQmlEngine>
#include <QSysInfo>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Connect/ConnectCrypto.h"
#include "engine/Public/Connect/QrCode.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Jam/JamServerAuth.h"
#include "engine/Public/Jam/JamServers.h"

using namespace unsignedhx;

namespace {
    QString TypeName(const ConnectDeviceType T) {
        switch (T) {
            case ConnectDeviceType::Desktop: return QStringLiteral("desktop");
            case ConnectDeviceType::Laptop: return QStringLiteral("laptop");
            case ConnectDeviceType::Phone: return QStringLiteral("phone");
            case ConnectDeviceType::Tablet: return QStringLiteral("tablet");
            case ConnectDeviceType::Web: return QStringLiteral("web");
        }
        return QStringLiteral("desktop");
    }

    QString StateName(const ConnectPlayState S) {
        switch (S) {
            case ConnectPlayState::Idle: return QStringLiteral("idle");
            case ConnectPlayState::Loading: return QStringLiteral("loading");
            case ConnectPlayState::Playing: return QStringLiteral("playing");
            case ConnectPlayState::Paused: return QStringLiteral("paused");
        }
        return QStringLiteral("idle");
    }

    QString StageName(const ConnectPairingStage S) {
        switch (S) {
            case ConnectPairingStage::None: return QStringLiteral("none");
            case ConnectPairingStage::Starting: return QStringLiteral("starting");
            case ConnectPairingStage::CodeShown: return QStringLiteral("code");
            case ConnectPairingStage::Requested: return QStringLiteral("requested");
            case ConnectPairingStage::Confirm: return QStringLiteral("confirm");
            case ConnectPairingStage::Joining: return QStringLiteral("joining");
            case ConnectPairingStage::JoinerConfirm: return QStringLiteral("joiner-confirm");
            case ConnectPairingStage::Done: return QStringLiteral("done");
            case ConnectPairingStage::Failed: return QStringLiteral("failed");
        }
        return QStringLiteral("none");
    }

    /** This device's name: the setting, else the PC's name. */
    std::string DeviceNameSetting() {
        Settings Store;
        (void)Store.Load(Paths::GetSettingsFile());
        std::string Name = Store.Get<std::string>("connect.device_name", "");
        if (Name.empty()) {
            Name = S(QSysInfo::machineHostName());
        }
        return Name.empty() ? std::string("Unrecorded") : Name.substr(0, 64);
    }
} // namespace

ConnectBridge::ConnectBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    Ticker.setInterval(500);
    connect(&Ticker, &QTimer::timeout, this, &ConnectBridge::positionChanged);
    if (!EngineRef) {
        return;
    }
    const QPointer<QObject> Self(this);
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::ConnectChanged>([this, Self](const Events::ConnectChanged& E) {
        PostToGui(Self, [this, S = E.Snapshot] { ApplySnapshot(S); });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::ConnectNoticeRaised>([this, Self](const Events::ConnectNoticeRaised& E) {
        PostToGui(Self, [this, Text = Q(E.Notice.Text)] { emit toast(Text); });
    }));
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::ConnectVolumeRequested>([this, Self](const Events::ConnectVolumeRequested& E) {
        PostToGui(Self, [this, V = E.Volume, M = E.bMuted] { emit volumeRequested(V / 100.0, M.has_value(), M.value_or(false)); });
    }));
    // Joins this device's group if it has one; sends nothing otherwise.
    ConnectClient& C = EngineRef->Connect();
    C.SetDeviceInfo(DeviceNameSetting(), ConnectDeviceType::Desktop);
    C.Start(ServerPlan());
}

ConnectBridge::~ConnectBridge() = default;

ConnectBridge* ConnectBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new ConnectBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

QString ConnectBridge::validateCode(const QString& Text) {
    return ConnectCrypto::NormaliseCode(S(Text)) ? QString() : tr("A code is 8 letters and digits, like ABCD-1234.");
}

JamServerPlan ConnectBridge::ServerPlan() const {
    Settings Store;
    (void)Store.Load(Paths::GetSettingsFile());
    const std::string Custom = Store.Get<std::string>("jam.server_url", "");
    const std::string Choice = JamServers::EffectiveChoice(Store.Get<std::string>("jam.server", ""), Custom);
    std::vector<std::string> Keys;
    if (Result<std::vector<std::string>> Parsed = JamServerAuth::ParsePinnedKeys(Store.Get<std::string>("jam.server_key", "")); Parsed) {
        Keys = std::move(*Parsed);
    }
    // A code may live on any configured server, so the join order (the chosen one first) serves both.
    return JamServers::PlanJoin(Choice, Custom, Keys);
}

void ConnectBridge::ApplySnapshot(const ConnectSnapshot& Snapshot) {
    Snap = Snapshot;
    if (Snap.Pairing.QrText != QrFor) {
        QrFor = Snap.Pairing.QrText;
        QrRows.clear();
        if (!QrFor.empty()) {
            if (Result<QrCode> Qr = QrCode::Encode(QrFor); Qr) {
                for (int Y = 0; Y < Qr->GetSize(); ++Y) {
                    QString RowText;
                    for (int X = 0; X < Qr->GetSize(); ++X) {
                        RowText += Qr->IsDark(X, Y) ? QLatin1Char('1') : QLatin1Char('0');
                    }
                    QrRows.push_back(RowText);
                }
            }
        }
    }
    const ConnectDeviceView* R = Remote();
    if (R && R->State == ConnectPlayState::Playing) {
        if (!Ticker.isActive()) Ticker.start();
    } else {
        Ticker.stop();
    }
    emit changed();
    emit positionChanged();
}

const ConnectDeviceView* ConnectBridge::Remote() const {
    if (Snap.ActiveDeviceId.empty() || Snap.ActiveDeviceId == Snap.SelfId) {
        return nullptr;
    }
    for (const ConnectDeviceView& D : Snap.Devices) {
        if (D.Id == Snap.ActiveDeviceId && !D.bSelf) {
            return &D;
        }
    }
    return nullptr;
}

QVariantMap ConnectBridge::Row(const ConnectDeviceView& D) const {
    QVariantMap M = {{QStringLiteral("id"), Q(D.Id)},
                     {QStringLiteral("name"), D.bHasPresence ? Q(D.Name) : tr("A device")},
                     {QStringLiteral("type"), TypeName(D.Type)},
                     {QStringLiteral("isSelf"), D.bSelf},
                     {QStringLiteral("canPlay"), D.bCanPlay},
                     {QStringLiteral("active"), D.bActive},
                     {QStringLiteral("state"), StateName(D.State)},
                     {QStringLiteral("positionMs"), static_cast<double>(D.PositionMs)},
                     {QStringLiteral("durationMs"), static_cast<double>(D.DurationMs)},
                     {QStringLiteral("volume"), D.Volume / 100.0},
                     {QStringLiteral("muted"), D.bMuted}};
    if (D.Now) {
        M.insert(QStringLiteral("videoId"), Q(D.Now->VideoId));
        M.insert(QStringLiteral("title"), Q(D.Now->Title));
        M.insert(QStringLiteral("artist"), Q(D.Now->Artist));
        M.insert(QStringLiteral("thumbnail"), Q(D.Now->ThumbnailUrl));
    }
    return M;
}

QString ConnectBridge::GetConnection() const {
    switch (Snap.Connection) {
        case ConnectConnectionState::Off: return QStringLiteral("off");
        case ConnectConnectionState::Connecting: return QStringLiteral("connecting");
        case ConnectConnectionState::Connected: return QStringLiteral("connected");
        case ConnectConnectionState::Reconnecting: return QStringLiteral("reconnecting");
    }
    return QStringLiteral("off");
}

QVariantList ConnectBridge::GetDevices() const {
    QVariantList Out;
    for (const ConnectDeviceView& D : Snap.Devices) {
        Out.push_back(Row(D));
    }
    return Out;
}

QString ConnectBridge::GetActiveDeviceId() const { return Q(Snap.ActiveDeviceId); }

bool ConnectBridge::IsRemoteActive() const {
    const ConnectDeviceView* R = Remote();
    return R && R->Now.has_value();
}

QVariantMap ConnectBridge::GetRemoteDevice() const {
    const ConnectDeviceView* R = Remote();
    return R ? Row(*R) : QVariantMap{};
}

double ConnectBridge::GetRemotePositionMs() const {
    const ConnectDeviceView* R = Remote();
    if (!R) {
        return 0.0;
    }
    double Pos = static_cast<double>(R->PositionMs);
    if (R->State == ConnectPlayState::Playing) {
        Pos += static_cast<double>(std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch() - Snap.SnapshotWallMs));
    }
    return R->DurationMs > 0 ? std::min(Pos, static_cast<double>(R->DurationMs)) : Pos;
}

QVariantMap ConnectBridge::GetPairing() const {
    const ConnectPairingState& P = Snap.Pairing;
    return {{QStringLiteral("stage"), StageName(P.Stage)},
            {QStringLiteral("inviter"), P.bInviter},
            {QStringLiteral("code"), Q(P.Code)},
            {QStringLiteral("qrSize"), static_cast<int>(QrRows.size())},
            {QStringLiteral("qrRows"), QrRows},
            {QStringLiteral("expiresAtMs"), static_cast<double>(P.ExpiresAtWallMs)},
            {QStringLiteral("sas"), Q(P.Sas)},
            {QStringLiteral("peerName"), Q(P.PeerName)},
            {QStringLiteral("peerType"), TypeName(P.PeerType)},
            {QStringLiteral("message"), Q(P.Message)}};
}

QString ConnectBridge::GetTransfer() const { return Q(Snap.Transfer); }
QString ConnectBridge::GetServerLabel() const { return Q(Snap.ServerLabel); }
QString ConnectBridge::GetRemoteUrl() const { return Q(Snap.RemoteUrl); }
QString ConnectBridge::GetDeviceName() const { return Q(Snap.SelfName); }

// --- Commands ---

void ConnectBridge::addDevice() {
    if (EngineRef) {
        EngineRef->Connect().Start(ServerPlan()); // the latest server choice for a new group
        EngineRef->Connect().AddDevice();
    }
}

void ConnectBridge::joinWithCode(const QString& Code) {
    if (EngineRef) {
        EngineRef->Connect().Start(ServerPlan());
        EngineRef->Connect().JoinWithCode(S(Code));
    }
}

void ConnectBridge::approvePairing() {
    if (EngineRef) EngineRef->Connect().ApprovePairing();
}
void ConnectBridge::declinePairing() {
    if (EngineRef) EngineRef->Connect().DeclinePairing();
}
void ConnectBridge::cancelPairing() {
    if (EngineRef) EngineRef->Connect().CancelPairing();
}
void ConnectBridge::dismissPairing() {
    if (EngineRef) EngineRef->Connect().DismissPairing();
}
void ConnectBridge::removeDevice(const QString& DeviceId) {
    if (EngineRef) EngineRef->Connect().RemoveDevice(S(DeviceId));
}
void ConnectBridge::leaveGroup() {
    if (EngineRef) EngineRef->Connect().LeaveGroup();
}
void ConnectBridge::setDeviceName(const QString& Name) {
    if (EngineRef) EngineRef->Connect().SetDeviceInfo(S(Name.trimmed().left(64)), ConnectDeviceType::Desktop);
}
void ConnectBridge::transferTo(const QString& DeviceId) {
    if (EngineRef) EngineRef->Connect().TransferTo(S(DeviceId));
}
void ConnectBridge::playHere() {
    if (EngineRef && !Snap.SelfId.empty()) EngineRef->Connect().TransferTo(Snap.SelfId);
}

void ConnectBridge::remoteTogglePause() {
    if (EngineRef && Remote()) EngineRef->Connect().SendCommand(Snap.ActiveDeviceId, ConnectCommand{.Action = "toggle"});
}
void ConnectBridge::remoteNext() {
    if (EngineRef && Remote()) EngineRef->Connect().SendCommand(Snap.ActiveDeviceId, ConnectCommand{.Action = "next"});
}
void ConnectBridge::remotePrevious() {
    if (EngineRef && Remote()) EngineRef->Connect().SendCommand(Snap.ActiveDeviceId, ConnectCommand{.Action = "previous"});
}
void ConnectBridge::remoteSeek(const double PositionMs) {
    if (EngineRef && Remote()) {
        EngineRef->Connect().SendCommand(Snap.ActiveDeviceId, ConnectCommand{.Action = "seek", .PosMs = static_cast<std::int64_t>(std::max(0.0, PositionMs))});
    }
}
void ConnectBridge::setRemoteVolume(const double Linear) {
    if (EngineRef && Remote()) {
        EngineRef->Connect().SendCommand(Snap.ActiveDeviceId, ConnectCommand{.Action = "volume", .Volume = static_cast<int>(std::lround(std::clamp(Linear, 0.0, 1.0) * 100.0))});
    }
}
void ConnectBridge::reportLocalVolume(const double Linear, const bool bMuted) {
    if (EngineRef) EngineRef->Connect().SetLocalVolume(static_cast<int>(std::lround(std::clamp(Linear, 0.0, 1.0) * 100.0)), bMuted);
}

void ConnectBridge::simulateForTest(const QVariantMap& State) {
    if (EngineRef) {
        return;
    }
    ConnectSnapshot T;
    const QVariantList Devices = State.value(QStringLiteral("devices")).toList();
    T.bHasGroup = !Devices.isEmpty() || State.contains(QStringLiteral("pairing"));
    T.Connection = T.bHasGroup ? ConnectConnectionState::Connected : ConnectConnectionState::Off;
    T.ServerLabel = "Europe (Ireland)";
    T.RemoteUrl = "https://52.19.60.1/connect/";
    T.ActiveDeviceId = S(State.value(QStringLiteral("active")).toString());
    for (const QVariant& V : Devices) {
        const QVariantMap M = V.toMap();
        ConnectDeviceView D;
        D.Id = S(M.value(QStringLiteral("id")).toString());
        D.bSelf = M.value(QStringLiteral("isSelf")).toBool();
        D.bHasPresence = true;
        D.Name = S(M.value(QStringLiteral("name")).toString());
        const QString Type = M.value(QStringLiteral("type"), QStringLiteral("desktop")).toString();
        D.Type = Type == QLatin1String("phone") ? ConnectDeviceType::Phone : Type == QLatin1String("laptop") ? ConnectDeviceType::Laptop : ConnectDeviceType::Desktop;
        D.bCanPlay = M.value(QStringLiteral("canPlay"), true).toBool();
        const QString St = M.value(QStringLiteral("state"), QStringLiteral("idle")).toString();
        D.State = St == QLatin1String("playing") ? ConnectPlayState::Playing : St == QLatin1String("paused") ? ConnectPlayState::Paused : ConnectPlayState::Idle;
        if (M.contains(QStringLiteral("videoId"))) {
            D.Now = JamTrack{.VideoId = S(M.value(QStringLiteral("videoId")).toString()), .Title = S(M.value(QStringLiteral("title")).toString()),
                             .Artist = S(M.value(QStringLiteral("artist")).toString()), .Album = {}, .DurationMs = M.value(QStringLiteral("durationMs")).toLongLong(),
                             .ThumbnailUrl = S(M.value(QStringLiteral("thumbnail")).toString())};
        }
        D.PositionMs = M.value(QStringLiteral("positionMs")).toLongLong();
        D.DurationMs = M.value(QStringLiteral("durationMs")).toLongLong();
        D.Volume = M.value(QStringLiteral("volume"), 80).toInt();
        D.bActive = D.Id == T.ActiveDeviceId;
        if (D.bSelf) {
            T.SelfId = D.Id;
            T.SelfName = D.Name;
            T.bSelfActive = D.bActive;
        }
        T.Devices.push_back(std::move(D));
    }
    if (State.contains(QStringLiteral("pairing"))) {
        const QVariantMap P = State.value(QStringLiteral("pairing")).toMap();
        const QString Stage = P.value(QStringLiteral("stage")).toString();
        static const std::pair<const char*, ConnectPairingStage> Stages[] = {
            {"starting", ConnectPairingStage::Starting}, {"code", ConnectPairingStage::CodeShown},  {"requested", ConnectPairingStage::Requested},
            {"confirm", ConnectPairingStage::Confirm},   {"joining", ConnectPairingStage::Joining}, {"joiner-confirm", ConnectPairingStage::JoinerConfirm},
            {"done", ConnectPairingStage::Done},         {"failed", ConnectPairingStage::Failed}};
        for (const auto& [Name, Value] : Stages) {
            if (Stage == QLatin1String(Name)) T.Pairing.Stage = Value;
        }
        T.Pairing.bInviter = P.value(QStringLiteral("inviter"), true).toBool();
        T.Pairing.Code = S(P.value(QStringLiteral("code")).toString());
        T.Pairing.QrText = S(P.value(QStringLiteral("qr")).toString());
        T.Pairing.Sas = S(P.value(QStringLiteral("sas")).toString());
        T.Pairing.PeerName = S(P.value(QStringLiteral("peerName")).toString());
        T.Pairing.Message = S(P.value(QStringLiteral("message")).toString());
        T.Pairing.ExpiresAtWallMs = QDateTime::currentMSecsSinceEpoch() + 120000;
    }
    T.SnapshotWallMs = QDateTime::currentMSecsSinceEpoch();
    ApplySnapshot(T);
}
