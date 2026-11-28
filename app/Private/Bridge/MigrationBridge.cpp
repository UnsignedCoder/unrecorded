#include "app/Public/Bridge/MigrationBridge.h"

#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QPointer>
#include <QQmlEngine>
#include <QUrl>
#include <QUrlQuery>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Migration/MigrationService.h"
#include "engine/Public/Migration/SpotifyClient.h"

namespace unsignedhx {

namespace {
    /** The port the setup guide registers (`migration.spotify_port`'s default). */
    constexpr int DefaultPort = 43821;
    /** Pending rows shown per pair. */
    constexpr int PendingShown = 200;

    QString OriginName(const SourceOrigin O) {
        switch (O) {
            case SourceOrigin::SpotifyApi: return QStringLiteral("api");
            case SourceOrigin::SpotifyExport: return QStringLiteral("export");
            case SourceOrigin::None: break;
        }
        return QStringLiteral("none");
    }

    QString ModeName(const SyncStartMode M) {
        switch (M) {
            case SyncStartMode::SourceIsYtm: return QStringLiteral("ytm");
            case SyncStartMode::SourceIsSpotify: return QStringLiteral("spotify");
            case SyncStartMode::Merge: break;
        }
        return QStringLiteral("merge");
    }

    QString OpLabel(const SyncOp Op) {
        switch (Op) {
            case SyncOp::AddToYtm: return QStringLiteral("add_ytm");
            case SyncOp::RemoveFromYtm: return QStringLiteral("remove_ytm");
            case SyncOp::AddToSpotify: return QStringLiteral("add_spotify");
            case SyncOp::RemoveFromSpotify: return QStringLiteral("remove_spotify");
        }
        return {};
    }

    QVariantMap PairToVariant(const SyncPairView& P) {
        QVariantList Pending;
        for (const SyncChange& C : P.Pending) {
            if (Pending.size() >= PendingShown) {
                break;
            }
            Pending.push_back(QVariantMap{{QStringLiteral("op"), OpLabel(C.Op)}, {QStringLiteral("title"), Q(C.Title)}, {QStringLiteral("artists"), Q(C.Artists)}});
        }
        return {{QStringLiteral("id"), Q(P.Id)},
                {QStringLiteral("name"), Q(P.Name)},
                {QStringLiteral("liked"), P.bLikedSongs},
                {QStringLiteral("status"), Q(P.Status)},
                {QStringLiteral("statusText"), Q(P.StatusText)},
                {QStringLiteral("lastSync"), static_cast<qint64>(P.LastSyncAtUnix)},
                {QStringLiteral("linked"), P.Linked},
                {QStringLiteral("pendingAdds"), P.PendingAdds},
                {QStringLiteral("pendingRemoves"), P.PendingRemoves},
                {QStringLiteral("unmatched"), P.Unmatched},
                {QStringLiteral("canUndo"), P.bCanUndo},
                {QStringLiteral("pending"), Pending}};
    }

    QVariantMap CandidateToVariant(const MatchCandidate& C) {
        return {{QStringLiteral("videoId"), Q(C.VideoId)}, {QStringLiteral("title"), Q(C.Title)},       {QStringLiteral("artists"), Q(C.Artists)},
                {QStringLiteral("album"), Q(C.Album)},     {QStringLiteral("duration"), C.DurationSeconds}, {QStringLiteral("explicit"), C.bExplicit},
                {QStringLiteral("score"), C.Score}};
    }

    /** The settings this bridge reads (SettingsBridge validates them on write). */
    std::pair<std::string, int> ReadSettings() {
        Settings Store;
        (void)Store.Load(Paths::GetSettingsFile());
        const std::string Id = Store.Get<std::string>("migration.spotify_client_id", "");
        const int Port = Store.Get<int>("migration.spotify_port", DefaultPort);
        return {Id, Port >= 1024 && Port <= 65535 ? Port : DefaultPort};
    }
} // namespace

MigrationBridge::MigrationBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    State = SnapshotToVariant(MigrationSnapshot{});
    if (!EngineRef) {
        return;
    }
    const QPointer<QObject> Self(this);
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::MigrationChanged>([this, Self](const Events::MigrationChanged& E) {
        PostToGui(Self, [this, V = SnapshotToVariant(E.Snapshot)] {
            const bool bPhaseChanged = State.value(QStringLiteral("phase")) != V.value(QStringLiteral("phase"));
            State = V;
            emit stateChanged();
            if (bPhaseChanged) {
                refreshReview();
            }
        });
    }));
    // The playlist pickers read the synced library.
    Subscriptions.push_back(EngineRef->Events().Subscribe<Events::LibraryUpdated>([this, Self](const Events::LibraryUpdated&) {
        PostToGui(Self, [this] { emit stateChanged(); });
    }));
    Refresh();
}

MigrationBridge::~MigrationBridge() = default;

MigrationBridge* MigrationBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new MigrationBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

QVariantMap MigrationBridge::SnapshotToVariant(const MigrationSnapshot& S) {
    QVariantList Playlists;
    for (int I = 0; I < static_cast<int>(S.Source.Playlists.size()); ++I) {
        const MigrationSourcePlaylist& P = S.Source.Playlists[static_cast<std::size_t>(I)];
        Playlists.push_back(QVariantMap{{QStringLiteral("index"), I},
                                        {QStringLiteral("name"), Q(P.Name)},
                                        {QStringLiteral("tracks"), P.Tracks},
                                        {QStringLiteral("total"), P.TotalItems},
                                        {QStringLiteral("readable"), P.bReadable},
                                        {QStringLiteral("owned"), P.bOwned},
                                        {QStringLiteral("spotifyId"), Q(P.SpotifyId)}});
    }
    const MigrationCounts& C = S.Counts;
    const QVariantMap Counts{{QStringLiteral("songs"), C.Songs},
                             {QStringLiteral("matched"), C.Matched},
                             {QStringLiteral("uncertain"), C.Uncertain},
                             {QStringLiteral("notFound"), C.NotFound},
                             {QStringLiteral("skipped"), C.Skipped},
                             {QStringLiteral("pending"), C.Pending},
                             {QStringLiteral("written"), C.Written},
                             {QStringLiteral("toWrite"), C.ToWrite},
                             {QStringLiteral("albumsDone"), C.AlbumsDone},
                             {QStringLiteral("albumsTotal"), C.AlbumsTotal},
                             {QStringLiteral("artistsDone"), C.ArtistsDone},
                             {QStringLiteral("artistsTotal"), C.ArtistsTotal},
                             {QStringLiteral("playlistsDone"), C.PlaylistsDone},
                             {QStringLiteral("playlistsTotal"), C.PlaylistsTotal}};
    QVariantList Pairs;
    for (const SyncPairView& P : S.Pairs) {
        Pairs.push_back(PairToVariant(P));
    }
    QVariantList SetupPairs;
    for (const SyncPairView& P : S.SetupPairs) {
        SetupPairs.push_back(PairToVariant(P));
    }
    return {{QStringLiteral("spotifyConnected"), S.bSpotifyConnected},
            {QStringLiteral("connecting"), S.bConnecting},
            {QStringLiteral("spotifyName"), Q(S.SpotifyName)},
            {QStringLiteral("source"),
             QVariantMap{{QStringLiteral("origin"), OriginName(S.Source.Origin)},
                         {QStringLiteral("liked"), S.Source.Liked},
                         {QStringLiteral("albums"), S.Source.Albums},
                         {QStringLiteral("artists"), S.Source.Artists},
                         {QStringLiteral("skipped"), S.Source.Skipped},
                         {QStringLiteral("playlists"), Playlists}}},
            {QStringLiteral("loadingSource"), S.bLoadingSource},
            {QStringLiteral("sourceProgress"), Q(S.SourceProgress)},
            {QStringLiteral("phase"), QString::fromLatin1(MigrationPhaseName(S.Phase))},
            {QStringLiteral("paused"), S.bPaused},
            {QStringLiteral("running"), S.bRunning},
            {QStringLiteral("counts"), Counts},
            {QStringLiteral("currentItem"), Q(S.CurrentItem)},
            {QStringLiteral("lastError"), Q(S.LastError)},
            {QStringLiteral("syncEnabled"), S.bSyncEnabled},
            {QStringLiteral("syncBusy"), S.bSyncBusy},
            {QStringLiteral("pollMinutes"), S.PollMinutes},
            {QStringLiteral("lastPoll"), static_cast<qint64>(S.LastPollUnix)},
            {QStringLiteral("pairs"), Pairs},
            {QStringLiteral("setupPending"), S.bSetupPending},
            {QStringLiteral("setupPairs"), SetupPairs},
            {QStringLiteral("setupMode"), ModeName(S.SetupMode)},
            {QStringLiteral("accountMismatch"), S.bAccountMismatch}};
}

QVariantList MigrationBridge::ReviewToVariant(const std::vector<MigrationReviewItem>& Items) {
    QVariantList Out;
    for (const MigrationReviewItem& R : Items) {
        QVariantList Candidates;
        for (const MatchCandidate& C : R.Candidates) {
            Candidates.push_back(CandidateToVariant(C));
        }
        Out.push_back(QVariantMap{{QStringLiteral("key"), Q(R.Key)},
                                  {QStringLiteral("title"), Q(R.Title)},
                                  {QStringLiteral("artists"), Q(R.Artists)},
                                  {QStringLiteral("album"), Q(R.Album)},
                                  {QStringLiteral("duration"), R.DurationMs / 1000},
                                  {QStringLiteral("confidence"), QString::fromLatin1(MatchConfidenceName(R.Confidence))},
                                  {QStringLiteral("candidates"), Candidates}});
    }
    return Out;
}

bool MigrationBridge::isValidClientId(const QString& ClientId) { return SpotifyClient::IsValidClientId(S(ClientId)); }

bool MigrationBridge::IsAuthorizeUrl(const QUrl& Url) {
    return Url.isValid() && Url.scheme() == QLatin1String("https") && Url.host() == QLatin1String("accounts.spotify.com") &&
           Url.path() == QLatin1String("/authorize") && Url.userInfo().isEmpty() && (Url.port() == -1 || Url.port() == 443);
}

QVariantList MigrationBridge::GetYtmPlaylists() const {
    QVariantList Out;
    if (!EngineRef) {
        return Out;
    }
    if (const std::shared_ptr<const LibrarySnapshot> Lib = EngineRef->GetLibrary()) {
        for (const Playlist& P : Lib->Playlists) {
            if (P.bOwned && P.Id != "LM") {
                Out.push_back(QVariantMap{{QStringLiteral("id"), Q(P.Id)}, {QStringLiteral("title"), Q(P.Title)}, {QStringLiteral("count"), P.TrackCount}});
            }
        }
    }
    return Out;
}

QString MigrationBridge::GetRedirectUri() const { return QStringLiteral("http://127.0.0.1:%1/callback").arg(ReadSettings().second); }

void MigrationBridge::Refresh() {
    if (!EngineRef) {
        return;
    }
    State = SnapshotToVariant(EngineRef->Migration().GetSnapshot());
    emit stateChanged();
    refreshReview();
}

void MigrationBridge::SetMessage(const QString& Text) {
    if (Message == Text) {
        return;
    }
    Message = Text;
    emit messageChanged();
}

bool MigrationBridge::Ready() {
    if (EngineRef) {
        return true;
    }
    SetMessage(tr("Migration is unavailable in this build."));
    return false;
}

std::function<void(Result<void>)> MigrationBridge::Report(const QString& Success) {
    const QPointer<QObject> Self(this);
    return [this, Self, Success](Result<void> R) {
        const QString Problem = R ? QString() : Q(R.error().Message);
        const bool bCancelled = !R && R.error().Code == ErrorCode::Cancelled;
        PostToGui(Self, [this, Problem, bCancelled, Success] {
            SetMessage(bCancelled ? QString() : Problem);
            if (!Problem.isEmpty() && !bCancelled) {
                emit toast(Problem);
            } else if (Problem.isEmpty() && !Success.isEmpty()) {
                emit toast(Success);
            }
            refreshReview();
        });
    };
}

void MigrationBridge::settingsUpdated() { emit settingsChanged(); }

void MigrationBridge::copyRedirectUri() const {
    if (QClipboard* Board = QGuiApplication::clipboard()) {
        Board->setText(GetRedirectUri());
    }
}

// --- Spotify ---

void MigrationBridge::connectSpotify() {
    if (!Ready()) {
        return;
    }
    const auto [ClientId, Port] = ReadSettings();
    if (!SpotifyClient::IsValidClientId(ClientId)) {
        SetMessage(tr("Paste your Spotify app's client id first (32 characters, 0-9 and a-f)."));
        return;
    }
    SetMessage({});
    const QPointer<QObject> Self(this);
    // Called on the sign-in thread: hand the URL to the GUI thread and never wait for it.
    auto OpenBrowser = [Self](const std::string& Url) {
        const QUrl Parsed(Q(Url), QUrl::StrictMode);
        if (!IsAuthorizeUrl(Parsed)) {
            return false;
        }
        PostToGui(Self, [Parsed] { QDesktopServices::openUrl(Parsed); }); // ExternalUrlGuard sees this too
        return true;
    };
    EngineRef->Migration().ConnectSpotify(ClientId, static_cast<std::uint16_t>(Port), std::move(OpenBrowser), Report(tr("Spotify is connected")));
}

void MigrationBridge::cancelConnect() {
    if (Ready()) {
        EngineRef->Migration().CancelConnect();
    }
}

void MigrationBridge::disconnectSpotify() {
    if (Ready()) {
        EngineRef->Migration().DisconnectSpotify(Report(tr("Spotify is disconnected")));
    }
}

bool MigrationBridge::openDeveloperDashboard() const { return QDesktopServices::openUrl(QUrl(QStringLiteral("https://developer.spotify.com/dashboard"))); }

bool MigrationBridge::openExportPage() const { return QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.spotify.com/account/privacy/"))); }

// --- Source ---

void MigrationBridge::loadFromSpotify() {
    if (!Ready()) {
        return;
    }
    const QPointer<QObject> Self(this);
    EngineRef->Migration().LoadFromSpotify([this, Self](Result<MigrationSourceSummary> R) {
        const QString Problem = R ? QString() : Q(R.error().Message);
        PostToGui(Self, [this, Problem] {
            SetMessage(Problem);
            if (!Problem.isEmpty()) {
                emit toast(Problem);
            }
        });
    });
}

void MigrationBridge::importExport(const QVariantList& FolderOrFiles) {
    if (!Ready()) {
        return;
    }
    std::vector<std::filesystem::path> Paths;
    for (const QVariant& V : FolderOrFiles) {
        const QUrl Url = V.toUrl().isValid() && !V.toUrl().isEmpty() ? V.toUrl() : QUrl(V.toString());
        if (!Url.isLocalFile()) {
            continue; // file:// only: never a network location
        }
        const QString Local = Url.toLocalFile();
        if (Local.startsWith(QLatin1String("//")) || Local.startsWith(QLatin1String("\\\\"))) {
            continue; // no UNC paths (an export lives on this PC)
        }
        Paths.emplace_back(Local.toStdWString());
    }
    if (Paths.empty()) {
        SetMessage(tr("Pick the folder you extracted the Spotify export into."));
        return;
    }
    const QPointer<QObject> Self(this);
    EngineRef->Migration().ImportExport(std::move(Paths), [this, Self](Result<MigrationSourceSummary> R) {
        const QString Problem = R ? QString() : Q(R.error().Message);
        PostToGui(Self, [this, Problem] {
            SetMessage(Problem);
            if (!Problem.isEmpty()) {
                emit toast(Problem);
            }
        });
    });
}

// --- Migration ---

void MigrationBridge::startMigration(const QVariantMap& Selection) {
    if (!Ready()) {
        return;
    }
    MigrationSelection Sel;
    Sel.bLikedSongs = Selection.value(QStringLiteral("liked"), true).toBool();
    Sel.bPlaylists = Selection.value(QStringLiteral("playlists"), true).toBool();
    Sel.bAlbums = Selection.value(QStringLiteral("albums"), false).toBool();
    Sel.bArtists = Selection.value(QStringLiteral("artists"), false).toBool();
    for (const QVariant& I : Selection.value(QStringLiteral("playlistIndexes")).toList()) {
        bool bOk = false;
        const int Index = I.toInt(&bOk);
        if (bOk && Index >= 0 && Index < 100'000) {
            Sel.PlaylistIndexes.push_back(Index);
        }
    }
    // An explicit empty list with playlists on means "none of them", not "all".
    if (Sel.bPlaylists && Selection.contains(QStringLiteral("playlistIndexes")) && Sel.PlaylistIndexes.empty()) {
        Sel.bPlaylists = false;
    }
    EngineRef->Migration().StartMigration(Sel, Report());
}

void MigrationBridge::pause() {
    if (Ready()) {
        EngineRef->Migration().Pause();
    }
}

void MigrationBridge::resume() {
    if (Ready()) {
        EngineRef->Migration().Resume();
    }
}

void MigrationBridge::cancel() {
    if (Ready()) {
        EngineRef->Migration().Cancel();
    }
}

void MigrationBridge::clearJob() {
    if (Ready()) {
        EngineRef->Migration().ClearJob();
        refreshReview();
    }
}

void MigrationBridge::refreshReview() {
    if (!EngineRef) {
        return;
    }
    Review = ReviewToVariant(EngineRef->Migration().GetReviewItems(500));
    emit reviewChanged();
}

void MigrationBridge::resolveReview(const QString& Key, const QString& VideoId) {
    if (!Ready()) {
        return;
    }
    if (Result<void> R = EngineRef->Migration().ResolveReview(S(Key), S(VideoId)); !R) {
        SetMessage(Q(R.error().Message));
        return;
    }
    refreshReview();
}

void MigrationBridge::searchForReview(const QString& Key, const QString& Query) {
    if (!Ready()) {
        return;
    }
    const QPointer<QObject> Self(this);
    EngineRef->Migration().SearchForReview(S(Key), S(Query), [this, Self, Key](Result<std::vector<MatchCandidate>> R) {
        QVariantList Out;
        QString Problem;
        if (R) {
            for (const MatchCandidate& C : *R) {
                Out.push_back(CandidateToVariant(C));
            }
        } else {
            Problem = Q(R.error().Message);
        }
        PostToGui(Self, [this, Key, Out, Problem] {
            SetMessage(Problem);
            emit reviewSearchResults(Key, Out);
        });
    });
}

void MigrationBridge::applyReview() {
    if (Ready()) {
        EngineRef->Migration().ApplyReview();
    }
}

// --- Sync ---

void MigrationBridge::previewSync(const QString& Mode, const QVariantList& Pairs) {
    if (!Ready()) {
        return;
    }
    const SyncStartMode M = Mode == QLatin1String("ytm") ? SyncStartMode::SourceIsYtm : Mode == QLatin1String("spotify") ? SyncStartMode::SourceIsSpotify : SyncStartMode::Merge;
    std::vector<SyncPairSetup> Setup;
    for (const QVariant& V : Pairs) {
        const QVariantMap P = V.toMap();
        SyncPairSetup One;
        One.bLikedSongs = P.value(QStringLiteral("liked")).toBool();
        One.SpotifyPlaylistId = S(P.value(QStringLiteral("spotifyId")).toString());
        One.YtmPlaylistId = S(P.value(QStringLiteral("ytmId")).toString());
        One.Name = S(P.value(QStringLiteral("name")).toString());
        Setup.push_back(std::move(One));
    }
    EngineRef->Migration().PreviewSyncSetup(M, std::move(Setup), Report());
}

void MigrationBridge::confirmSync() {
    if (Ready()) {
        EngineRef->Migration().ConfirmSyncSetup(Report(tr("Two-way sync is on")));
    }
}

void MigrationBridge::discardSync() {
    if (Ready()) {
        EngineRef->Migration().DiscardSyncSetup();
    }
}

void MigrationBridge::setSyncEnabled(const bool bEnabled) {
    if (Ready()) {
        EngineRef->Migration().SetSyncEnabled(bEnabled);
    }
}

void MigrationBridge::setPollMinutes(const int Minutes) {
    if (Ready()) {
        EngineRef->Migration().SetPollMinutes(Minutes);
    }
}

void MigrationBridge::syncNow() {
    if (Ready()) {
        EngineRef->Migration().SyncNow(Report());
    }
}

void MigrationBridge::previewSyncNow() {
    if (Ready()) {
        EngineRef->Migration().PreviewSyncNow(Report());
    }
}

void MigrationBridge::resolvePending(const QString& PairId, const bool bApply) {
    if (Ready()) {
        EngineRef->Migration().ResolvePending(S(PairId), bApply, Report());
    }
}

void MigrationBridge::undoLastSync(const QString& PairId) {
    if (Ready()) {
        EngineRef->Migration().UndoLastSync(S(PairId), Report(tr("The last sync was undone")));
    }
}

void MigrationBridge::removePair(const QString& PairId) {
    if (Ready()) {
        EngineRef->Migration().RemovePair(S(PairId));
    }
}

} // namespace unsignedhx
