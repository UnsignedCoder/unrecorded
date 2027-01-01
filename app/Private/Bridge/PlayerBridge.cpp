#include "app/Public/Bridge/PlayerBridge.h"

#include <algorithm>
#include <cmath>
#include <set>

#include <QQmlEngine>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"

namespace unsignedhx {

namespace {
    /** YouTube Music's playlist size limit. */
    constexpr std::size_t MaxPlaylistTracks = 5000;
    /** How long a seek target overrides stale snapshots. */
    constexpr auto SeekGrace = std::chrono::seconds{3};
    /** A snapshot this close to the seek target means the engine has caught up. */
    constexpr qint64 SeekToleranceMs = 1500;

    QString ContextKindName(const QueueContext::Kind Kind) {
        switch (Kind) {
            case QueueContext::Kind::None:     return QStringLiteral("none");
            case QueueContext::Kind::Playlist: return QStringLiteral("playlist");
            case QueueContext::Kind::Album:    return QStringLiteral("album");
            case QueueContext::Kind::Artist:   return QStringLiteral("artist");
            case QueueContext::Kind::Radio:    return QStringLiteral("radio");
            case QueueContext::Kind::Search:   return QStringLiteral("search");
            case QueueContext::Kind::Single:   return QStringLiteral("single");
        }
        return QStringLiteral("none");
    }
} // namespace

PlayerBridge::PlayerBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {
    PositionTimer.setInterval(250);
    connect(&PositionTimer, &QTimer::timeout, this, &PlayerBridge::Poll);
    SaveTimer.setSingleShot(true);
    SaveTimer.setInterval(400);
    connect(&SaveTimer, &QTimer::timeout, this, &PlayerBridge::FlushSettings);
    if (!EngineRef) {
        return;
    }
    Queue = &EngineRef->Queue();
    Actions = DefaultHooks();
    SettingsFile = Paths::GetSettingsFile();
    LoadSettings();
    PushVolume();
    Apply(EngineRef->Playback().GetSnapshot());
    RefreshQueueState();
    EventBus& Bus = EngineRef->Events();
    Subscriptions.push_back(Bus.Subscribe<Events::PlaybackChanged>([this, Self = QPointer<QObject>(this)](const Events::PlaybackChanged& E) {
        PostToGui(Self, [this, S = E.Snapshot] { Apply(S); });
    }));
    Subscriptions.push_back(Bus.Subscribe<Events::QueueChanged>([this, Self = QPointer<QObject>(this)](const Events::QueueChanged&) {
        PostToGui(Self, [this] { RefreshQueueState(); });
    }));
    ApplySleepTimer(EngineRef->GetSleepTimer(), false);
    Subscriptions.push_back(Bus.Subscribe<Events::SleepTimerChanged>([this, Self = QPointer<QObject>(this)](const Events::SleepTimerChanged& E) {
        PostToGui(Self, [this, State = E.State, bEnded = E.bEnded] { ApplySleepTimer(State, bEnded); });
    }));
}

PlayerBridge::PlayerBridge(QueueModel* InQueue, std::filesystem::path InSettingsFile, Hooks InHooks, QObject* Parent)
    : QObject(Parent), Queue(InQueue), Actions(std::move(InHooks)), SettingsFile(std::move(InSettingsFile)) {
    PositionTimer.setInterval(250);
    SaveTimer.setSingleShot(true);
    SaveTimer.setInterval(400);
    connect(&SaveTimer, &QTimer::timeout, this, &PlayerBridge::FlushSettings);
    LoadSettings();
    RefreshQueueState();
}

PlayerBridge::~PlayerBridge() {
    FlushSettings();
}

PlayerBridge* PlayerBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new PlayerBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

PlayerBridge::Hooks PlayerBridge::DefaultHooks() {
    Engine* E = EngineRef;
    Hooks H;
    H.Rate = [E](const std::string& VideoId, const QString& Rating, std::function<void(Result<void>)> Done) {
        const LikeStatus Status = Rating == QStringLiteral("like") ? LikeStatus::Like : Rating == QStringLiteral("dislike") ? LikeStatus::Dislike : LikeStatus::Indifferent;
        E->RateTrack(VideoId, Status, std::move(Done));
    };
    H.CreatePlaylist = [E](const std::string& Title, const std::vector<std::string>& Ids, std::function<void(Result<std::string>)> Done) {
        E->CreatePlaylist(Title, "", "PRIVATE", Ids, std::move(Done));
    };
    H.IsSignedIn = [E] { return E->IsSignedIn(); };
    return H;
}

// --- Snapshot ---

void PlayerBridge::Apply(const PlaybackSnapshot& NewSnapshot) {
    const std::uint64_t NewItem = NewSnapshot.Current ? NewSnapshot.Current->ItemId : 0;
    const bool bTrackChanged = NewItem != CurrentItemId || NewSnapshot.Current.has_value() != Snapshot.Current.has_value();
    const bool bNewError = !NewSnapshot.LastError.empty()
                           && (NewSnapshot.LastError != Snapshot.LastError || NewSnapshot.LastErrorVideoId != Snapshot.LastErrorVideoId);
    // Region-unavailable tracks: skipped ones never surface as LastError (the next track clears it).
    QStringList NewlyUnavailable;
    for (const std::string& Id : NewSnapshot.UnavailableVideoIds) {
        const QString QId = Q(Id);
        if (!Unavailable.contains(QId)) {
            Unavailable.insert(QId);
            NewlyUnavailable.push_back(QId);
        }
    }
    PlaybackSnapshot Next = NewSnapshot;
    // Optimistic seek: hold the target until the engine reports something near it.
    if (PendingSeekMs >= 0) {
        const bool bCaughtUp = std::llabs(Next.Position.count() - PendingSeekMs) <= SeekToleranceMs;
        if (bTrackChanged || bCaughtUp || std::chrono::steady_clock::now() > PendingSeekUntil) {
            PendingSeekMs = -1;
        } else {
            Next.Position = std::chrono::milliseconds{PendingSeekMs};
        }
    }
    // Optimistic play/pause: hold the requested icon until the engine agrees, the track changes
    // or the grace period ends.
    if (PendingPlaying >= 0) {
        const bool bAgrees = IsSnapshotPlaying(Next) == (PendingPlaying == 1) && Next.State != PlayerState::Loading;
        if (bTrackChanged || bAgrees || std::chrono::steady_clock::now() > PendingPlayingUntil) {
            PendingPlaying = -1;
        }
    }
    const bool bPositionChanged = Next.Position != Snapshot.Position;
    Snapshot = std::move(Next);
    // Every property is updated before any signal goes out, so a trackChanged handler reads the
    // new track's like state and buffered ranges, not the previous track's (review batch 4).
    bool bLikeChanged = false;
    if (bTrackChanged) {
        CurrentItemId = NewItem;
        TrackMap = Snapshot.Current ? Convert::ToVariant(Snapshot.Current->Song) : QVariantMap{};
        const QString Id = TrackMap.value("videoId").toString();
        CurrentVideoId = Id;
        const QString NewLike = LikeOverrides.value(Id, TrackMap.value("like", QStringLiteral("none")).toString());
        if (NewLike != Like) {
            Like = NewLike;
            bLikeChanged = true;
        }
    }
    QVariantList NewBuffered;
    const double DurationMs = static_cast<double>(Snapshot.Duration.count());
    for (const auto& [From, To] : Snapshot.BufferedRanges) {
        NewBuffered.push_back(QVariantList{std::round(From * DurationMs), std::round(To * DurationMs)});
    }
    const bool bBufferedChanged = NewBuffered != Buffered;
    if (bBufferedChanged) {
        Buffered = std::move(NewBuffered);
    }
    if (bTrackChanged) {
        emit trackChanged();
    }
    if (bLikeChanged) {
        emit likeChanged();
    }
    if (bBufferedChanged) {
        emit bufferedChanged();
    }
    emit changed();
    if (!NewlyUnavailable.isEmpty()) {
        ++UnavailableRevision;
        emit unavailableChanged();
    }
    if (bNewError && Snapshot.LastErrorCode == ErrorCode::WebViewOutdated) {
        emit webViewOutdated(Q(Snapshot.LastError));
    } else if (bNewError) {
        const bool bRegion = Snapshot.LastErrorCode == ErrorCode::Unplayable || Snapshot.LastErrorCode == ErrorCode::RegionRestricted;
        emit playbackError(bRegion ? tr("Not available in your region: %1").arg(Q(Snapshot.LastError)) : Q(Snapshot.LastError), bRegion);
    } else if (!NewlyUnavailable.isEmpty()) {
        emit playbackError(tr("Skipped %n song(s) that aren't available in your region", nullptr, static_cast<int>(NewlyUnavailable.size())), true);
    }
    if (bPositionChanged) {
        emit positionChanged();
    }
    // Smooth position only while it moves.
    if (Snapshot.State == PlayerState::Playing && EngineRef) {
        if (!PositionTimer.isActive()) {
            PositionTimer.start();
        }
    } else {
        PositionTimer.stop();
    }
}

void PlayerBridge::Poll() {
    if (!EngineRef) {
        return;
    }
    Apply(EngineRef->Playback().GetSnapshot());
}

void PlayerBridge::RefreshQueueState() {
    if (!Queue) {
        return;
    }
    const bool bNewShuffle = Queue->IsShuffled();
    QString NewRepeat;
    switch (Queue->GetRepeat()) {
        case RepeatMode::Off: NewRepeat = QStringLiteral("off"); break;
        case RepeatMode::All: NewRepeat = QStringLiteral("all"); break;
        case RepeatMode::One: NewRepeat = QStringLiteral("one"); break;
    }
    const QueueContext Context = Queue->GetContext();
    const QVariantMap NewContext{{"kind", ContextKindName(Context.Type)}, {"id", Q(Context.Id)}, {"title", Q(Context.Title)}};
    const int NewLength = static_cast<int>(Queue->GetItems().size());
    if (bNewShuffle == bShuffle && NewRepeat == Repeat && NewContext == QueueContextMap && NewLength == QueueLength) {
        return;
    }
    bShuffle = bNewShuffle;
    Repeat = NewRepeat;
    QueueContextMap = NewContext;
    QueueLength = NewLength;
    emit queueStateChanged();
}

QString PlayerBridge::GetState() const {
    return Convert::StateName(Snapshot.State);
}

bool PlayerBridge::IsPlaying() const {
    if (PendingPlaying >= 0) {
        return PendingPlaying == 1;
    }
    return IsSnapshotPlaying(Snapshot);
}

bool PlayerBridge::IsSnapshotPlaying(const PlaybackSnapshot& S) {
    return S.State == PlayerState::Playing || S.State == PlayerState::Buffering || S.State == PlayerState::Loading;
}

QString PlayerBridge::GetSource() const {
    return Q(Snapshot.Source);
}

QString PlayerBridge::GetLastError() const {
    return Q(Snapshot.LastError);
}

// --- Transport ---

void PlayerBridge::togglePause() {
    // Optimistic (ADR-0039): the icon flips now. The command can wait behind a stream that is
    // still resolving on the engine's worker, and the user must not see nothing happen.
    const QString State = GetState();
    if (State == QStringLiteral("playing") || State == QStringLiteral("paused") || State == QStringLiteral("loading") || State == QStringLiteral("buffering")) {
        PendingPlaying = IsPlaying() ? 0 : 1;
        PendingPlayingUntil = std::chrono::steady_clock::now() + PlayPauseGrace;
        emit changed();
    }
    if (EngineRef) {
        EngineRef->Playback().TogglePause();
    }
}

void PlayerBridge::next() {
    if (EngineRef) {
        EngineRef->Playback().Next();
    }
}

void PlayerBridge::previous() {
    if (EngineRef) {
        EngineRef->Playback().Previous();
    }
}

void PlayerBridge::seek(const qint64 PositionMs) {
    if (!Snapshot.Current) {
        return;
    }
    const qint64 Duration = Snapshot.Duration.count();
    const qint64 Target = std::clamp<qint64>(PositionMs, 0, Duration > 0 ? Duration : std::max<qint64>(0, PositionMs));
    PendingSeekMs = Target;
    PendingSeekUntil = std::chrono::steady_clock::now() + SeekGrace;
    if (Snapshot.Position.count() != Target) {
        Snapshot.Position = std::chrono::milliseconds{Target};
        emit positionChanged();
    }
    if (EngineRef) {
        EngineRef->Playback().Seek(std::chrono::milliseconds{Target});
    }
}

void PlayerBridge::stop() {
    if (EngineRef) {
        EngineRef->Playback().Stop();
    }
}

// --- Sleep timer (v22, ADR-0346) ---

QString PlayerBridge::GetSleepTimerMode() const {
    switch (Sleep.Mode) {
        case SleepTimerMode::Duration: return QStringLiteral("duration");
        case SleepTimerMode::EndOfTrack: return QStringLiteral("endOfTrack");
        case SleepTimerMode::Off: break;
    }
    return QStringLiteral("off");
}

void PlayerBridge::startSleepTimer(const int Minutes) {
    RequestSleepTimer(QStringLiteral("duration"), std::chrono::minutes{std::clamp(Minutes, 1, 24 * 60)});
}

void PlayerBridge::sleepAtEndOfTrack() {
    RequestSleepTimer(QStringLiteral("endOfTrack"), std::chrono::milliseconds{0});
}

void PlayerBridge::cancelSleepTimer() {
    RequestSleepTimer(QStringLiteral("off"), std::chrono::milliseconds{0});
}

void PlayerBridge::RequestSleepTimer(const QString& Mode, const std::chrono::milliseconds Length) {
    if (EngineRef) {
        if (Mode == QLatin1String("duration")) {
            EngineRef->SetSleepTimer(Length);
        } else if (Mode == QLatin1String("endOfTrack")) {
            EngineRef->SetSleepTimerEndOfTrack();
        } else {
            EngineRef->CancelSleepTimer();
        }
        return; // Events::SleepTimerChanged brings the new state
    }
    if (Actions.SetSleepTimer) {
        Actions.SetSleepTimer(Mode, Length);
        return;
    }
    // No engine (QML tests, previews): show the request as if the engine had taken it.
    SleepTimerState Local;
    if (Mode == QLatin1String("duration")) {
        Local = SleepTimerState{.Mode = SleepTimerMode::Duration, .Remaining = Length, .Length = Length};
    } else if (Mode == QLatin1String("endOfTrack")) {
        Local = SleepTimerState{.Mode = SleepTimerMode::EndOfTrack,
                                .Remaining = std::max(std::chrono::milliseconds{0}, Snapshot.Duration - Snapshot.Position)};
    }
    ApplySleepTimer(Local, false);
}

void PlayerBridge::ApplySleepTimer(const SleepTimerState& State, const bool bEnded) {
    const bool bWasEndOfTrack = Sleep.Mode == SleepTimerMode::EndOfTrack;
    if (State != Sleep) {
        Sleep = State;
        emit sleepTimerChanged();
    }
    if (bEnded) {
        emit toast(bWasEndOfTrack ? tr("Sleep timer: stopped at the end of the song") : tr("Sleep timer: paused"));
    }
}

void PlayerBridge::PushVolume() {
    if (EngineRef) {
        EngineRef->Playback().SetVolume(static_cast<float>(bMuted ? 0.0 : Volume));
    }
}

void PlayerBridge::setVolume(const double Linear) {
    const double Clamped = std::clamp(Linear, 0.0, 1.0);
    // Moving the slider while muted unmutes, as in every desktop player.
    if (Clamped == Volume && !(bMuted && Clamped > 0.0)) {
        return;
    }
    Volume = Clamped;
    if (bMuted && Clamped > 0.0) {
        bMuted = false;
    }
    PushVolume();
    ScheduleSave();
    emit volumeChanged();
}

void PlayerBridge::setMuted(const bool bValue) {
    if (bValue == bMuted) {
        return;
    }
    bMuted = bValue;
    PushVolume();
    ScheduleSave();
    emit volumeChanged();
}

// --- Rating ---

void PlayerBridge::rate(const QString& Rating) {
    const QString Id = TrackMap.value("videoId").toString();
    if (Id.isEmpty() || (Rating != QStringLiteral("like") && Rating != QStringLiteral("dislike") && Rating != QStringLiteral("none"))) {
        return;
    }
    if (!Actions.IsSignedIn || !Actions.IsSignedIn()) {
        emit toast(tr("Sign in to like or dislike songs."));
        return;
    }
    const QString Previous = Like;
    if (Previous == Rating) {
        return;
    }
    LikeOverrides.insert(Id, Rating);
    Like = Rating;
    emit likeChanged();
    if (!Actions.Rate) {
        return;
    }
    Actions.Rate(S(Id), Rating, [this, Self = QPointer<QObject>(this), Id, Rating, Previous](Result<void> R) {
        if (R) {
            return;
        }
        PostToGui(Self, [this, Id, Rating, Previous, M = R.error().Message] {
            // Revert only if nothing newer replaced this rating meanwhile.
            if (LikeOverrides.value(Id) == Rating) {
                LikeOverrides.insert(Id, Previous);
                if (TrackMap.value("videoId").toString() == Id) {
                    Like = Previous;
                    emit likeChanged();
                }
            }
            emit toast(tr("Couldn't update the rating: %1").arg(Q(M)));
        });
    });
}

// --- Queue modes ---

void PlayerBridge::setShuffle(const bool bEnabled) {
    if (Queue && Queue->IsShuffled() != bEnabled) {
        Queue->SetShuffle(bEnabled);
    }
    RefreshQueueState();
}

void PlayerBridge::setRepeat(const QString& Mode) {
    if (!Queue) {
        return;
    }
    Queue->SetRepeat(Mode == QStringLiteral("all") ? RepeatMode::All : Mode == QStringLiteral("one") ? RepeatMode::One : RepeatMode::Off);
    RefreshQueueState(); // repeat doesn't bump the queue revision, so no QueueChanged follows
}

void PlayerBridge::cycleRepeat() {
    setRepeat(Repeat == QStringLiteral("off") ? QStringLiteral("all") : Repeat == QStringLiteral("all") ? QStringLiteral("one") : QStringLiteral("off"));
}

bool PlayerBridge::saveQueueAsPlaylist(const QString& Title) {
    if (bSavingQueue) {
        return false;
    }
    if (!Actions.IsSignedIn || !Actions.IsSignedIn() || !Actions.CreatePlaylist) {
        emit queueSaved(false, tr("Sign in to save the queue as a playlist."), {});
        return false;
    }
    std::vector<std::string> Ids;
    std::set<std::string> Seen;
    if (Queue) {
        for (const QueueItem& Item : Queue->GetItems()) {
            if (!Item.Song.VideoId.empty() && Seen.insert(Item.Song.VideoId).second && Ids.size() < MaxPlaylistTracks) {
                Ids.push_back(Item.Song.VideoId);
            }
        }
    }
    if (Ids.empty()) {
        emit queueSaved(false, tr("The queue is empty."), {});
        return false;
    }
    const QString Name = Title.trimmed().isEmpty() ? tr("Saved queue") : Title.trimmed().left(150);
    bSavingQueue = true;
    emit savingQueueChanged();
    Actions.CreatePlaylist(S(Name), Ids, [this, Self = QPointer<QObject>(this), Name, Count = Ids.size()](Result<std::string> R) {
        PostToGui(Self, [this, Name, Count, bOk = R.has_value(), Value = R ? *R : R.error().Message] {
            bSavingQueue = false;
            emit savingQueueChanged();
            if (bOk) {
                emit queueSaved(true, tr("Saved %n song(s) to “%1”", nullptr, static_cast<int>(Count)).arg(Name), Q(Value));
            } else {
                emit queueSaved(false, tr("Couldn't save the queue: %1").arg(Q(Value)), {});
            }
        });
    });
    return true;
}

// --- Mini player ---

void PlayerBridge::setMiniPlayerPosition(const QPoint& Position) {
    if (bMiniPlayerPosSaved && Position == MiniPlayerPos) {
        return;
    }
    MiniPlayerPos = Position;
    bMiniPlayerPosSaved = true;
    ScheduleSave();
    emit miniPlayerPositionChanged();
}

// --- Settings ---

void PlayerBridge::LoadSettings() {
    if (SettingsFile.empty()) {
        return;
    }
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    Volume = std::clamp(Store.Get<double>("playback.volume", 1.0), 0.0, 1.0);
    bMuted = Store.Get<bool>("playback.muted", false);
    if (Store.Get<bool>("ui.mini_player.saved", false)) {
        MiniPlayerPos = QPoint(Store.Get<int>("ui.mini_player.x", 0), Store.Get<int>("ui.mini_player.y", 0));
        bMiniPlayerPosSaved = true;
    }
}

void PlayerBridge::ScheduleSave() {
    if (SettingsFile.empty()) {
        return;
    }
    bSettingsDirty = true;
    SaveTimer.start(); // debounced: a volume drag writes once
}

void PlayerBridge::FlushSettings() {
    SaveTimer.stop();
    if (!bSettingsDirty || SettingsFile.empty()) {
        return;
    }
    bSettingsDirty = false;
    // Read-modify-write so keys owned by others (themes, skins) survive.
    Settings Store;
    if (!Store.Load(SettingsFile)) {
        return;
    }
    Store.Set("playback.volume", Volume);
    Store.Set("playback.muted", bMuted);
    if (bMiniPlayerPosSaved) {
        Store.Set("ui.mini_player.saved", true);
        Store.Set("ui.mini_player.x", MiniPlayerPos.x());
        Store.Set("ui.mini_player.y", MiniPlayerPos.y());
    }
    (void)Store.Save();
}

} // namespace unsignedhx
