#include "engine/Public/Playback/PlaybackController.h"

#include <algorithm>
#include <cmath>
#include <future>

#include "engine/Public/Cache/AudioCacheManager.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Playback/PlaybackReporter.h"

namespace unsignedhx {

PlaybackController::PlaybackController(QueueModel& InQueue, Dependencies InDeps) : Queue(InQueue), Deps(std::move(InDeps)) {
    if (Deps.Native) {
        Deps.Native->SetStateCallback([this](PlayerState S) {
            Post([this, S] {
                if (Active == Deps.Native && S == PlayerState::Ended) {
                    OnTrackEnded();
                } else if (Active == Deps.Native && S == PlayerState::Error) {
                    CloseInstance(InstanceEndReason::Error);
                    Publish();
                } else {
                    Publish();
                }
            });
        });
        // Gapless / crossfade: the queued track became audible (decode thread).
        Deps.Native->SetTrackChangedCallback([this] {
            Post([this] {
                if (Active == Deps.Native) {
                    OnTrackChanged();
                }
            });
        });
    }
    Worker = std::jthread([this](std::stop_token Token) { WorkerLoop(Token); });
    Prefetcher = std::jthread([this](std::stop_token Token) { PrefetchLoop(Token); });
    Preloader = std::jthread([this](std::stop_token Token) { PreloadLoop(Token); });
}

PlaybackController::~PlaybackController() {
    Post([this] { CloseInstance(InstanceEndReason::Replaced); });
    WaitForCommands();
    {
        std::scoped_lock Lock(Mutex);
        if (PrefetchCancel) {
            PrefetchCancel->request_stop();
        }
    }
    Prefetcher.request_stop();
    Preloader.request_stop();
    Worker.request_stop();
    PrefetchCv.notify_all();
    PreloadCv.notify_all();
    Cv.notify_all();
    if (Prefetcher.joinable()) {
        Prefetcher.join();
    }
    if (Preloader.joinable()) {
        Preloader.join(); // a resolve in flight finishes first; its result is dropped with the command queue
    }
    if (Worker.joinable()) {
        Worker.join();
    }
    // Backends outlive us: make sure they can't call into a dead controller.
    if (Deps.Native) {
        Deps.Native->SetStateCallback(nullptr);
        Deps.Native->SetTrackChangedCallback(nullptr);
    }
    if (FallbackHooked) {
        FallbackHooked->SetStateCallback(nullptr);
    }
}

// --- Commands ---

void PlaybackController::BeginLoad(std::optional<QueueItem> Item, const int SkipsLeft, const LoadOptions Options) {
    // The queue moves and the snapshot shows the new item (Loading) right now, on the caller's
    // thread; only the newest request is loaded (ADR-0039). Without this, five quick "next"
    // presses resolved five streams in a row and the player bar lagged seconds behind.
    const std::uint64_t Generation = PublishPending(Item);
    Post([this, Generation, Item = std::move(Item), SkipsLeft, Options]() mutable {
        if (Generation != LoadGeneration.load()) {
            return; // superseded by a newer play/next/previous before we got to it
        }
        LoadAndPlay(std::move(Item), SkipsLeft, Generation, Options);
    });
}

std::uint64_t PlaybackController::PublishPending(const std::optional<QueueItem>& Item) {
    std::scoped_lock Order(PublishOrder);
    std::function<void(const PlaybackSnapshot&)> Callback;
    PlaybackSnapshot Copy;
    std::uint64_t Generation = 0;
    {
        std::scoped_lock Lock(Mutex);
        // Bumped under Mutex so the worker's "is my load still current?" checks are exact.
        Generation = ++LoadGeneration;
        bPendingLoad = Item.has_value();
        CuedPosition.reset(); // any load replaces a cued item
        Snapshot.Current = Item;
        Snapshot.State = Item ? PlayerState::Loading : PlayerState::Idle;
        Snapshot.Position = std::chrono::milliseconds{0};
        Snapshot.Duration = Item ? std::chrono::milliseconds{std::chrono::seconds{Item->Song.DurationSeconds}} : std::chrono::milliseconds{0};
        Snapshot.BufferedRanges.clear();
        Snapshot.bAd = false;
        bLiveNative.store(false);
        LivePositionMs.store(0);
        Callback = OnChange;
        Copy = Snapshot;
    }
    if (Callback) {
        Callback(Copy);
    }
    return Generation;
}

void PlaybackController::PlayCurrent() {
    BeginLoad(Queue.GetCurrent(), static_cast<int>(Queue.GetItems().size()), LoadOptions{});
}

void PlaybackController::PlayIndex(const std::size_t Index) {
    if (Queue.JumpTo(Index)) {
        BeginLoad(Queue.GetCurrent(), static_cast<int>(Queue.GetItems().size()), LoadOptions{});
    }
}

void PlaybackController::Next() {
    BeginLoad(Queue.Next(), static_cast<int>(Queue.GetItems().size()), LoadOptions{});
}

void PlaybackController::Previous() {
    // "Restart or go back" uses the last published position (at most a tick old), so the
    // decision, and the UI's answer to it, happen at once.
    bool bRestart = false;
    {
        std::scoped_lock Lock(Mutex);
        bRestart = !bPendingLoad && Snapshot.Current && Snapshot.Position > std::chrono::seconds(3);
    }
    if (bRestart) {
        Post([this] {
            if (Active) {
                Active->Seek(std::chrono::milliseconds{0});
                Publish();
                return;
            }
            {
                std::scoped_lock Lock(Mutex);
                if (!CuedPosition) {
                    return;
                }
                CuedPosition = std::chrono::milliseconds{0}; // a cued song restarts too, still without loading
            }
            Publish();
        });
        return;
    }
    BeginLoad(Queue.Previous(), 0, LoadOptions{});
}

void PlaybackController::LoadCurrent(const std::chrono::milliseconds StartPosition, const bool bStartPaused) {
    BeginLoad(Queue.GetCurrent(), 0, LoadOptions{.StartAt = StartPosition, .bStartPaused = bStartPaused});
}

void PlaybackController::SetPaused(const bool bPaused) {
    Post([this, bPaused] {
        if (!Active) {
            if (!bPaused) {
                (void)ResumeCue();
            }
            return;
        }
        const PlayerState Now = Active->GetState();
        if (bPaused && Now != PlayerState::Paused) {
            Active->Pause();
        } else if (!bPaused && Now != PlayerState::Playing) {
            Active->Play();
        }
        Publish();
    });
}

void PlaybackController::SetPlaybackRate(const double Rate) {
    PlaybackRate.store(std::clamp(Rate, 0.9, 1.1));
    Post([this] {
        if (Active) {
            Active->SetPlaybackRate(PlaybackRate.load());
        }
    });
}

bool PlaybackController::ResumeCue() {
    std::chrono::milliseconds From{0};
    {
        std::scoped_lock Lock(Mutex);
        if (!CuedPosition || bPendingLoad) {
            return false;
        }
        From = *CuedPosition;
    }
    BeginLoad(Queue.GetCurrent(), static_cast<int>(Queue.GetItems().size()), LoadOptions{.StartAt = From});
    return true;
}

void PlaybackController::Cue(const std::chrono::milliseconds Position) {
    Post([this, Position] {
        if (Active) {
            return;
        }
        {
            std::scoped_lock Lock(Mutex);
            const std::optional<QueueItem> Item = Queue.GetCurrent();
            if (bPendingLoad || !Item) {
                return;
            }
            const std::chrono::milliseconds Length{std::chrono::seconds{Item->Song.DurationSeconds}};
            Snapshot.Current = Item;
            CuedPosition = std::clamp(Position, std::chrono::milliseconds{0}, Length > std::chrono::milliseconds{0} ? Length : Position);
        }
        Publish();
    });
}

void PlaybackController::DropCue() {
    Post([this] {
        {
            std::scoped_lock Lock(Mutex);
            if (Active || !CuedPosition) {
                return;
            }
            CuedPosition.reset();
        }
        Publish(); // now Idle: the app shows the device that plays instead
    });
}

void PlaybackController::TogglePause() {
    Post([this] {
        if (!Active) {
            (void)ResumeCue(); // the restored song: play from where it was
            return;
        }
        if (Active->GetState() == PlayerState::Paused) {
            Active->Play();
        } else {
            Active->Pause();
        }
        Publish();
    });
}

void PlaybackController::Seek(const std::chrono::milliseconds Position) {
    Post([this, Position] {
        if (!Active) {
            bool bCued = false;
            {
                std::scoped_lock Lock(Mutex);
                if (CuedPosition) {
                    CuedPosition = std::max(Position, std::chrono::milliseconds{0});
                    bCued = true;
                }
            }
            if (bCued) {
                Publish(); // moving a cued song's position loads nothing
            }
            return;
        }
        if (Active) {
            TrackInstance(); // count what was heard before the jump
            Active->Seek(Position);
            if (!InstanceId.empty()) {
                EmitInstance({.Type = PlaybackInstanceEvent::Kind::Seeked, .MediaMs = Position.count(), .FromMs = InstancePosition.count(),
                              .ToMs = Position.count(), .bByUser = true});
                InstancePosition = Position;
            }
            Publish();
        }
    });
}

void PlaybackController::Stop() {
    {
        // Cancels a load that is still queued or resolving.
        std::scoped_lock Lock(Mutex);
        ++LoadGeneration;
        bPendingLoad = false;
        CuedPosition.reset();
    }
    Post([this] {
        CloseInstance(InstanceEndReason::Stopped);
        EndReporting();
        if (Active) {
            Active->Stop(); // drops a queued next track too
        }
        Active = nullptr;
        Transition = {};
        Publish();
    });
}

void PlaybackController::SetVolume(const float Linear) {
    Post([this, Linear] {
        Volume = std::clamp(Linear, 0.0f, 1.0f);
        if (Active) {
            Active->SetVolume(OutputVolume());
        }
    });
}

void PlaybackController::SetFadeGain(const float Gain) {
    Post([this, Gain] {
        FadeGain = std::clamp(Gain, 0.0f, 1.0f);
        if (Active) {
            Active->SetVolume(OutputVolume());
        }
    });
}

void PlaybackController::SetDuckGain(const float Gain) {
    // NaN or out of range means "no duck": a bad value must never silence or boost the output.
    const float Clamped = std::isfinite(Gain) ? std::clamp(Gain, 0.0f, 1.0f) : 1.0f;
    DuckGainValue.store(Clamped);
    Post([this, Clamped] {
        DuckGain = Clamped;
        if (Active) {
            Active->SetVolume(OutputVolume());
        }
    });
}

void PlaybackController::SetSleepGain(const float Gain) {
    Post([this, Gain] {
        SleepGain = std::clamp(Gain, 0.0f, 1.0f);
        if (Active) {
            Active->SetVolume(OutputVolume());
        }
    });
}

float PlaybackController::OutputVolume() const {
    // The sleep fade is a volume factor like the handoff fade. The backends map volume through a
    // cubic curve (Player::SetVolume), so the duck, an amplitude factor, goes in as its cube root:
    // a duck of 0.2 is 0.2 of the amplitude at any volume and at any point of a sleep fade.
    return Volume * FadeGain * SleepGain * std::cbrt(DuckGain);
}

void PlaybackController::SetStopAfterTrack(const bool bEnabled) {
    bStopAfterTrack.store(bEnabled);
    Post([this] { PlanNextTransition(); }); // drops a queued next track, or allows one again
}

void PlaybackController::SetStoppedAfterTrackCallback(std::function<void()> Callback) {
    std::scoped_lock Lock(Mutex);
    OnStoppedAfterTrack = std::move(Callback);
}

void PlaybackController::SetPrefetchAllowed(const bool bAllowed) {
    if (bPrefetchAllowed.exchange(bAllowed) == bAllowed) {
        return;
    }
    Post([this] { PlanPrefetch(); });
}

void PlaybackController::SetOutputDevice(std::string DeviceId) {
    Post([this, Id = std::move(DeviceId)] {
        if (Deps.Native) {
            Deps.Native->SetOutputDevice(Id);
        }
    });
}

void PlaybackController::SetAutoAdvance(const bool bEnabled) {
    bAutoAdvance.store(bEnabled);
    Post([this] { PlanNextTransition(); }); // a Jam starting drops a queued next track
}

void PlaybackController::SetGapless(const bool bEnabled) {
    bGapless.store(bEnabled);
    Post([this] { PlanNextTransition(); });
}

void PlaybackController::SetCrossfade(const std::chrono::milliseconds Length) {
    CrossfadeMs.store(std::clamp<long long>(Length.count(), 0, 12'000));
    Post([this] { PlanNextTransition(); });
}

void PlaybackController::SetBackendChoice(const BackendChoice Choice) {
    Post([this, Choice] { Deps.Choice = Choice; });
}

void PlaybackController::DetachFallback() {
    std::promise<void> Done;
    std::future<void> Finished = Done.get_future();
    Post([this, &Done] {
        if (FallbackHooked) {
            if (Active == FallbackHooked) {
                CloseInstance(InstanceEndReason::Stopped);
                EndReporting();
                Active->Stop();
                Active = nullptr;
                Transition = {};
                Publish();
            }
            FallbackHooked->SetStateCallback(nullptr);
            FallbackHooked = nullptr;
        }
        Done.set_value();
    });
    Finished.wait();
}

// --- Queries ---

PlaybackSnapshot PlaybackController::GetSnapshot() const {
    std::scoped_lock Lock(Mutex);
    return Snapshot;
}

std::chrono::milliseconds PlaybackController::GetLivePosition() const {
    // The native backend outlives the controller, so reading its clock from any thread is safe;
    // the flag only says whether that clock belongs to the track on screen.
    if (bLiveNative.load() && Deps.Native) {
        return Deps.Native->GetPosition();
    }
    return std::chrono::milliseconds{LivePositionMs.load()};
}

void PlaybackController::SetChangeCallback(std::function<void(const PlaybackSnapshot&)> Callback) {
    std::scoped_lock Lock(Mutex);
    OnChange = std::move(Callback);
}

bool PlaybackController::IsPlayable(const std::string& VideoId) const {
    return IsOnlineNow() || (Deps.Cache && Deps.Cache->IsCached(VideoId));
}

void PlaybackController::WaitForCommands() {
    std::unique_lock Lock(Mutex);
    IdleCv.wait(Lock, [&] { return (Commands.empty() && !bBusy) || Worker.get_stop_token().stop_requested(); });
}

void PlaybackController::WaitIdle() {
    std::unique_lock Lock(Mutex);
    IdleCv.wait(Lock, [&] { return Commands.empty() && !bBusy && PrefetchPlan.empty() && PrefetchCurrent.empty() && !PendingPreload && !bPreloadBusy; });
}

bool PlaybackController::IsOnlineNow() const {
    return !Deps.IsOnline || Deps.IsOnline();
}

// --- Worker ---

void PlaybackController::Post(std::function<void()> Command) {
    {
        std::scoped_lock Lock(Mutex);
        Commands.push_back(std::move(Command));
    }
    Cv.notify_one();
}

void PlaybackController::WorkerLoop(std::stop_token Token) {
    while (!Token.stop_requested()) {
        std::function<void()> Command;
        {
            std::unique_lock Lock(Mutex);
            Cv.wait_for(Lock, Token, std::chrono::seconds(1), [&] { return !Commands.empty(); });
            if (Token.stop_requested()) {
                return;
            }
            if (!Commands.empty()) {
                Command = std::move(Commands.front());
                Commands.pop_front();
            }
            bBusy = true;
        }
        if (Command) {
            Command();
        } else {
            Tick();
        }
        {
            std::scoped_lock Lock(Mutex);
            bBusy = false;
        }
        IdleCv.notify_all();
    }
}

IPlaybackBackend* PlaybackController::AcquireFallback() {
    IPlaybackBackend* Fallback = Deps.GetFallback ? Deps.GetFallback() : nullptr;
    if (Fallback && Fallback != FallbackHooked) {
        FallbackHooked = Fallback;
        Fallback->SetStateCallback([this, Fallback](PlayerState S) {
            Post([this, Fallback, S] {
                if (Active == Fallback && S == PlayerState::Ended) {
                    OnTrackEnded();
                } else if (Active == Fallback && S == PlayerState::Error) {
                    CloseInstance(InstanceEndReason::Error);
                    Publish();
                } else {
                    Publish();
                }
            });
        });
    }
    return Fallback;
}

void PlaybackController::EndReporting() {
    if (bReporting && Deps.Reporter && Active) {
        Deps.Reporter->Update(Active->GetPosition(), false);
        Deps.Reporter->End();
    }
    bReporting = false;
}

void PlaybackController::LoadAndPlay(std::optional<QueueItem> Item, int SkipsLeft, const std::uint64_t Generation, const LoadOptions Options) {
    CurrentGeneration = Generation;
    CloseInstance(PendingCloseReason);
    PendingCloseReason = InstanceEndReason::Skipped;
    EndReporting();
    if (Active) {
        Active->Stop(); // drops a queued next track too
    }
    Active = nullptr;
    bFromCache = false;
    bEndHandled = false;
    Transition = {};
    {
        std::scoped_lock Lock(Mutex);
        PendingPreload.reset(); // one already resolving is dropped when it reports (stale serial)
    }
    if (!Item) {
        {
            std::scoped_lock Lock(Mutex);
            if (Generation == LoadGeneration.load()) {
                bPendingLoad = false;
                Snapshot.Current.reset();
            }
        }
        Publish();
        return;
    }
    {
        // Skipping past unplayable tracks: show each one as it is tried.
        std::scoped_lock Lock(Mutex);
        if (Generation == LoadGeneration.load()) {
            bPendingLoad = true;
            Snapshot.Current = Item;
            Snapshot.Duration = std::chrono::seconds{Item->Song.DurationSeconds};
        }
    }
    const std::string& VideoId = Item->Song.VideoId;
    Result<void> Loaded = MakeError(ErrorCode::Unknown, "not loaded");

    // 1. The encrypted cache first: instant, and the only way to play offline.
    if (Deps.Cache && Deps.Cache->IsCached(VideoId)) {
        if (Result<std::shared_ptr<IByteSource>> Source = Deps.Cache->Open(VideoId); Source) {
            Loaded = Deps.Native->LoadSource(std::move(*Source), Deps.Cache->GetLoudnessDb(VideoId));
            if (Loaded) {
                Active = Deps.Native;
                bFromCache = true;
            }
        } else {
            Loaded = std::unexpected(Source.error());
        }
        if (!Loaded) {
            YTM_LOG(LogCache, Warning, "{}: cached copy unusable ({}); streaming instead", VideoId, Loaded.error().ToString());
        }
    }
    // 2./3. Stream it, if we're online.
    if (!Active) {
        if (!IsOnlineNow()) {
            Loaded = MakeError(ErrorCode::NetworkUnavailable, "offline and not downloaded");
        } else {
            IPlaybackBackend* Backend = Deps.Choice == BackendChoice::Native ? Deps.Native : AcquireFallback();
            if (!Backend) {
                Loaded = MakeError(ErrorCode::InvalidState, "no playback backend available");
            } else {
                Loaded = Backend->Load(VideoId);
                if (Loaded) {
                    Active = Backend;
                } else if (Backend == Deps.Native && ShouldRetryOnFallback(Loaded.error())) {
                    YTM_LOG(LogFallback, Info, "{}: native failed ({}); retrying on the fallback", VideoId, Loaded.error().ToString());
                    if (IPlaybackBackend* Fallback = AcquireFallback(); Fallback) {
                        Loaded = Fallback->Load(VideoId);
                        if (Loaded) {
                            Active = Fallback;
                        }
                    }
                }
            }
        }
    }
    if (Generation != LoadGeneration.load()) {
        // The user moved on while this stream resolved: don't start it, the newer request is queued.
        if (Active) {
            Active->Stop();
            Active = nullptr;
        }
        bFromCache = false;
        return;
    }
    if (!Active) {
        YTM_LOG(LogAudio, Warning, "{} skipped: {}", VideoId, Loaded.error().ToString());
        {
            std::scoped_lock Lock(Mutex);
            if (SkipsLeft <= 0 && Generation == LoadGeneration.load()) {
                bPendingLoad = false; // nothing more to try: the snapshot shows the real (idle) state
            }
            Snapshot.LastError = Item->Song.Title + ": " + Loaded.error().Message;
            Snapshot.LastErrorCode = Loaded.error().Code;
            Snapshot.LastErrorVideoId = VideoId;
            const ErrorCode Code = Loaded.error().Code;
            std::vector<std::string>& Unavailable = Snapshot.UnavailableVideoIds;
            if ((Code == ErrorCode::Unplayable || Code == ErrorCode::RegionRestricted)
                && std::find(Unavailable.begin(), Unavailable.end(), VideoId) == Unavailable.end()) {
                if (Unavailable.size() >= PlaybackSnapshot::MaxUnavailableIds) {
                    Unavailable.erase(Unavailable.begin());
                }
                Unavailable.push_back(VideoId);
            }
        }
        // Skip to the next playable track, but never loop forever over an unplayable queue.
        if (SkipsLeft > 0) {
            LoadAndPlay(Queue.Next(), SkipsLeft - 1, Generation, LoadOptions{});
        } else {
            Publish();
        }
        return;
    }

    Active->SetVolume(OutputVolume());
    Active->SetPlaybackRate(PlaybackRate.load());
    bActiveRateControl.store(Active->SupportsRateControl());
    if (Options.StartAt.count() > 0) {
        Active->Seek(Options.StartAt);
    }
    if (Options.bStartPaused) {
        Active->Pause();
    } else {
        Active->Play();
    }
    // 4. Report native plays (YouTube's own player reports for itself on the fallback). A cached
    //    play resolved nothing, so it asks /player for the stats URLs alone; the music is
    //    already playing while that one request runs.
    // AI-queued plays stay out of YouTube's recommendation signals unless the user opted in (M12).
    const bool bSuppressReport = Item->Source.starts_with("ai:") && !bReportAiPlays.load();
    if (bSuppressReport) {
        YTM_LOG(LogAudio, Info, "{}: AI-queued play not reported (recommendations setting)", VideoId);
    } else if (Deps.Reporter && !bFromCache) {
        if (const PlaybackTracking* Tracking = Active->GetTracking()) {
            Deps.Reporter->Begin(*Tracking, std::chrono::seconds(Item->Song.DurationSeconds));
            bReporting = true;
        }
    } else if (Deps.Reporter && Deps.FetchTracking && IsOnlineNow()) {
        if (Result<PlaybackTracking> Tracking = Deps.FetchTracking(VideoId); Tracking) {
            Deps.Reporter->Begin(*Tracking, std::chrono::seconds(Item->Song.DurationSeconds));
            bReporting = true;
        } else {
            YTM_LOG(LogAudio, Info, "{}: cached play not reported ({})", VideoId, Tracking.error().ToString());
        }
    }
    OpenInstance(*Item);
    {
        std::scoped_lock Lock(Mutex);
        // A request that arrived since the check above keeps its pending item on screen; its
        // queued command stops this track in a moment.
        if (Generation == LoadGeneration.load()) {
            bPendingLoad = false;
            Snapshot.Current = std::move(Item);
            Snapshot.LastError.clear();
            Snapshot.LastErrorCode = ErrorCode::None;
            Snapshot.LastErrorVideoId.clear();
        }
    }
    Publish();
    PlanPrefetch();
    PlanNextTransition(); // a track shorter than the lead time pre-loads its successor at once
}

void PlaybackController::OpenInstance(const QueueItem& Item) {
    InstancePosition = std::chrono::milliseconds{0};
    bInstancePlaying = true;
    if (Result<std::string> NewInstance = PlaybackPings::MakeCpn(); NewInstance) {
        InstanceId = std::move(*NewInstance);
        EmitInstance({.Type = PlaybackInstanceEvent::Kind::Started, .Item = Item, .Source = bFromCache ? "cache" : Active->GetName()});
    } else {
        // No instance id means no instance events (history skips this play); playback itself goes on.
        YTM_LOG(LogAudio, Error, "Play instance not tracked: {}", NewInstance.error().ToString());
        InstanceId.clear();
    }
}

void PlaybackController::OnTrackEnded() {
    if (bEndHandled) {
        return;
    }
    bEndHandled = true;
    TrackInstance();
    Transition = {}; // whatever was being prepared is moot: the next track loads the ordinary way
    if (CurrentGeneration != LoadGeneration.load()) {
        return; // the user already asked for something else; that request is queued
    }
    PendingCloseReason = InstanceEndReason::Completed;
    if (bStopAfterTrack.exchange(false)) {
        StopAfterTrack();
        return;
    }
    if (!bAutoAdvance.load()) {
        Publish(); // the Jam decides what plays next; the snapshot shows Ended
        return;
    }
    std::optional<QueueItem> Item = Queue.Next();
    const std::uint64_t Generation = PublishPending(Item);
    LoadAndPlay(std::move(Item), static_cast<int>(Queue.GetItems().size()), Generation, LoadOptions{});
}

void PlaybackController::StopAfterTrack() {
    // Like Stop, but the finished play counts as Completed and the next item waits, cued at 0,
    // so play resumes with it (sleep timer "end of track", ADR-0345).
    CloseInstance(InstanceEndReason::Completed);
    EndReporting();
    if (Active) {
        Active->Stop();
    }
    Active = nullptr;
    Transition = {};
    const std::optional<QueueItem> Next = Queue.Next();
    std::function<void()> Callback;
    {
        std::scoped_lock Lock(Mutex);
        bPendingLoad = false;
        if (Next) {
            Snapshot.Current = Next;
            CuedPosition = std::chrono::milliseconds{0};
        } else {
            Snapshot.Current.reset();
            CuedPosition.reset();
        }
        Callback = OnStoppedAfterTrack;
    }
    YTM_LOG(LogAudio, Info, "Stopped after the track (sleep timer)");
    Publish();
    PlanPrefetch();
    if (Callback) {
        Callback();
    }
}

void PlaybackController::EmitInstance(PlaybackInstanceEvent Event) {
    if (!Deps.OnInstance) {
        return;
    }
    Event.InstanceId = InstanceId;
    if (Event.MediaMs == 0 && Active && Event.Type != PlaybackInstanceEvent::Kind::Started) {
        Event.MediaMs = Active->GetPosition().count();
    }
    Deps.OnInstance(Event);
}

void PlaybackController::TrackInstance() {
    if (InstanceId.empty() || !Active) {
        return;
    }
    const PlayerState State = Active->GetState();
    const bool bPlayingNow = State == PlayerState::Playing;
    const std::chrono::milliseconds Now = Active->GetPosition();
    const auto Delta = Now - InstancePosition;
    if (bInstancePlaying && Delta > std::chrono::milliseconds{0} && Delta <= std::chrono::milliseconds{3000}) {
        EmitInstance({.Type = PlaybackInstanceEvent::Kind::Progress, .MediaMs = Now.count(), .DeltaMs = Delta.count()});
    } else if (Delta > std::chrono::milliseconds{3000} || Delta < std::chrono::milliseconds{0}) {
        // A jump the user didn't ask for here (Jam hard seek, backend correction).
        EmitInstance({.Type = PlaybackInstanceEvent::Kind::Seeked, .MediaMs = Now.count(), .FromMs = InstancePosition.count(), .ToMs = Now.count()});
    }
    InstancePosition = Now;
    if (bInstancePlaying != bPlayingNow && State != PlayerState::Ended) {
        EmitInstance({.Type = bPlayingNow ? PlaybackInstanceEvent::Kind::Resumed : PlaybackInstanceEvent::Kind::Paused, .MediaMs = Now.count()});
        bInstancePlaying = bPlayingNow;
    }
}

void PlaybackController::CloseInstance(const InstanceEndReason Reason) {
    if (InstanceId.empty()) {
        return;
    }
    TrackInstance();
    EmitInstance({.Type = PlaybackInstanceEvent::Kind::Ended, .MediaMs = InstancePosition.count(), .Reason = Reason});
    InstanceId.clear();
}

void PlaybackController::CloseInstanceAt(const std::chrono::milliseconds Position) {
    if (InstanceId.empty()) {
        return;
    }
    // The player's clock already belongs to the next track: count up to where the old one stopped.
    const auto Delta = Position - InstancePosition;
    if (bInstancePlaying && Delta > std::chrono::milliseconds{0} && Delta <= std::chrono::milliseconds{3000}) {
        EmitInstance({.Type = PlaybackInstanceEvent::Kind::Progress, .MediaMs = Position.count(), .DeltaMs = Delta.count()});
    } else if (Delta != std::chrono::milliseconds{0} && (Delta > std::chrono::milliseconds{3000} || Delta < std::chrono::milliseconds{0})) {
        EmitInstance({.Type = PlaybackInstanceEvent::Kind::Seeked, .MediaMs = Position.count(), .FromMs = InstancePosition.count(), .ToMs = Position.count()});
    }
    InstancePosition = Position;
    EmitInstance({.Type = PlaybackInstanceEvent::Kind::Ended, .MediaMs = Position.count(), .Reason = InstanceEndReason::Completed});
    InstanceId.clear();
}

void PlaybackController::Tick() {
    TrackInstance();
    if (Active && bReporting && Deps.Reporter) {
        Deps.Reporter->Update(Active->GetPosition(), Active->GetState() == PlayerState::Playing);
    }
    if (Queue.GetRevision() != PlannedRevision) {
        PlanPrefetch();
    }
    PlanNextTransition(); // near the end: pre-load; queue edited: re-target
    PrefetchCv.notify_all(); // re-check online state
    if (Active) {
        Publish();
    }
}

void PlaybackController::Publish() {
    std::scoped_lock Order(PublishOrder); // snapshots reach the callback in the order they were taken
    std::function<void(const PlaybackSnapshot&)> Callback;
    PlaybackSnapshot Copy;
    {
        std::scoped_lock Lock(Mutex);
        Snapshot.bOnline = IsOnlineNow();
        if (bPendingLoad) {
            // A requested item is loading: it stays on screen as Loading (its duration from the
            // queue item), whatever the previous track's backend still reports.
            Snapshot.State = PlayerState::Loading;
            Snapshot.Position = std::chrono::milliseconds{0};
            Snapshot.Source.clear();
            Snapshot.bAd = false;
            Snapshot.BufferedRanges.clear();
        } else if (!Active && CuedPosition && Snapshot.Current) {
            // v16: the restored song, shown paused where it was; nothing is loaded yet.
            Snapshot.State = PlayerState::Paused;
            Snapshot.Position = *CuedPosition;
            Snapshot.Duration = std::chrono::milliseconds{std::chrono::seconds{Snapshot.Current->Song.DurationSeconds}};
            Snapshot.Source.clear();
            Snapshot.bAd = false;
            Snapshot.BufferedRanges.clear();
        } else {
            Snapshot.State = Active ? Active->GetState() : PlayerState::Idle;
            Snapshot.Position = Active ? Active->GetPosition() : std::chrono::milliseconds{0};
            Snapshot.Duration = Active ? Active->GetDuration() : std::chrono::milliseconds{0};
            Snapshot.Source = !Active ? "" : bFromCache ? "cache" : Active->GetName();
            Snapshot.bAd = Active && Active->IsPlayingAd();
            Snapshot.BufferedRanges = Active ? Active->GetBufferedRanges() : std::vector<std::pair<double, double>>{};
        }
        bLiveNative.store(!bPendingLoad && Active != nullptr && Active == Deps.Native);
        LivePositionMs.store(Snapshot.Position.count());
        Callback = OnChange;
        Copy = Snapshot;
    }
    if (Callback) {
        Callback(Copy);
    }
}

// --- Prefetch ---

void PlaybackController::PlanPrefetch() {
    if (!Deps.Cache || !Deps.Download || Deps.PrefetchCount <= 0) {
        return;
    }
    const std::vector<QueueItem> Items = Queue.GetItems();
    const std::size_t Current = Queue.GetCurrentIndex();
    std::vector<std::string> Plan;
    // The network policy may forbid prefetch (mobile data, Data Saver): an empty plan also
    // cancels the download in flight below.
    const std::size_t Want = bPrefetchAllowed.load() ? static_cast<std::size_t>(Deps.PrefetchCount) : 0;
    for (std::size_t I = Current + 1; I < Items.size() && Plan.size() < Want; ++I) {
        const std::string& Id = Items[I].Song.VideoId;
        if (!Deps.Cache->IsCached(Id)) {
            Plan.push_back(Id);
        }
    }
    {
        std::scoped_lock Lock(Mutex);
        PlannedRevision = Queue.GetRevision();
        std::erase_if(Plan, [&](const std::string& Id) { return PrefetchFailed.contains(Id); });
        PrefetchPlan = std::move(Plan);
        // The track being downloaded is no longer wanted: cancel it.
        if (!PrefetchCurrent.empty() && std::ranges::find(PrefetchPlan, PrefetchCurrent) == PrefetchPlan.end() && PrefetchCancel) {
            PrefetchCancel->request_stop();
        }
        // The one in flight is not re-queued.
        std::erase(PrefetchPlan, PrefetchCurrent);
    }
    PrefetchCv.notify_all();
    IdleCv.notify_all();
}

void PlaybackController::PrefetchLoop(std::stop_token Token) {
    while (!Token.stop_requested()) {
        std::string VideoId;
        std::stop_token JobToken;
        {
            std::unique_lock Lock(Mutex);
            PrefetchCv.wait(Lock, Token, [&] { return !PrefetchPlan.empty() && IsOnlineNow(); });
            if (Token.stop_requested()) {
                return;
            }
            VideoId = PrefetchPlan.front();
            PrefetchPlan.erase(PrefetchPlan.begin());
            PrefetchCurrent = VideoId;
            PrefetchCancel.emplace();
            JobToken = PrefetchCancel->get_token();
        }
        const auto Started = std::chrono::steady_clock::now();
        Result<DownloadedTrack> Track = Deps.Download(VideoId, JobToken);
        bool bFailed = false;
        if (Track) {
            if (Result<void> Stored = Deps.Cache->Store(VideoId, Track->Bytes, Track->Itag, Track->LoudnessDb); Stored) {
                YTM_LOG(LogCache, Info, "Prefetched {} ({} KB, itag {}) in {} ms", VideoId, Track->Bytes.size() / 1024, Track->Itag,
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Started).count());
            } else {
                bFailed = true;
                YTM_LOG(LogCache, Warning, "Prefetch of {} could not be stored: {}", VideoId, Stored.error().ToString());
            }
        } else if (Track.error().Code != ErrorCode::Cancelled) {
            bFailed = true;
            YTM_LOG(LogCache, Info, "Prefetch of {} failed: {}", VideoId, Track.error().ToString());
        }
        {
            std::scoped_lock Lock(Mutex);
            if (bFailed) {
                PrefetchFailed.insert(VideoId);
            }
            PrefetchCurrent.clear();
            PrefetchCancel.reset();
        }
        IdleCv.notify_all();
    }
}

// --- Gapless / crossfade (ADR-0247) ---

void PlaybackController::PlanNextTransition() {
    if (!Active || bEndHandled) {
        return;
    }
    {
        std::scoped_lock Lock(Mutex);
        if (bPendingLoad) {
            return; // a newer request replaces this track anyway
        }
    }
    const PlayerState State = Active->GetState();
    if (State != PlayerState::Playing && State != PlayerState::Paused) {
        return;
    }
    const std::optional<QueueItem> Next = Queue.PeekNext();
    const bool bNextCached = Next && Deps.Cache && Deps.Cache->IsCached(Next->Song.VideoId);
    const TransitionPlan Plan = PlanTransition(TransitionInputs{
        .bGapless = bGapless.load(),
        .Crossfade = std::chrono::milliseconds{CrossfadeMs.load()},
        .bAutoAdvance = bAutoAdvance.load() && !bStopAfterTrack.load(), // stop-after-track: nothing to hand over to
        .bActiveSupportsTransitions = Active == Deps.Native && Active->SupportsTransitions(),
        .bHasNext = Next.has_value(),
        .bNextCached = bNextCached,
        .bOnline = IsOnlineNow(),
        .bNativeChoice = Deps.Choice == BackendChoice::Native,
        .Position = Active->GetPosition(),
        .Duration = Active->GetDuration(),
    });
    LastPlan.store(Plan);

    if (Transition.Step != TransitionState::Phase::None) {
        // Keep what is prepared while it is still the queue's next item and still wanted (a seek
        // back makes it TooEarly, not unwanted). Anything else (a queue edit, repeat or shuffle
        // changed, a Jam began, the settings turned off) drops it, unless it is already fading in.
        const bool bSameTarget = Next && Next->ItemId == Transition.ItemId && Transition.Generation == CurrentGeneration;
        const bool bWanted = Plan == TransitionPlan::Preload || Plan == TransitionPlan::TooEarly;
        if (bSameTarget && bWanted) {
            return; // resolving, queued, or failed (not retried: the track switches the ordinary way)
        }
        if (!CancelTransition()) {
            return; // already audible or mixing: it completes and OnTrackChanged reconciles the queue
        }
    }
    if (Plan != TransitionPlan::Preload) {
        return;
    }
    // AI-queued plays that aren't reported don't need their stats URLs either.
    const bool bFetchTracking = bNextCached && !(Next->Source.starts_with("ai:") && !bReportAiPlays.load());
    Transition = TransitionState{.Step = TransitionState::Phase::Resolving,
                                 .Serial = ++TransitionSerial,
                                 .Generation = CurrentGeneration,
                                 .ItemId = Next->ItemId,
                                 .Item = Next,
                                 .bFromCache = bNextCached};
    {
        std::scoped_lock Lock(Mutex);
        PendingPreload = PreloadJob{.Serial = Transition.Serial, .VideoId = Next->Song.VideoId, .bCached = bNextCached, .bFetchTracking = bFetchTracking};
    }
    PreloadCv.notify_all();
    YTM_LOG(LogAudio, Info, "{}: pre-loading the next track ({})", Next->Song.VideoId, bNextCached ? "cache" : "stream");
}

bool PlaybackController::CancelTransition() {
    if (Transition.Step == TransitionState::Phase::Queued && Active && !Active->CancelNext()) {
        return false;
    }
    {
        std::scoped_lock Lock(Mutex);
        PendingPreload.reset();
    }
    Transition = {};
    return true;
}

void PlaybackController::OnPreloaded(const std::uint64_t Serial, std::shared_ptr<Result<std::unique_ptr<PreparedTrack>>> Prepared) {
    if (Transition.Step != TransitionState::Phase::Resolving || Transition.Serial != Serial || !Active) {
        return; // stale: the track changed, the queue moved on or the transition was dropped
    }
    const std::string VideoId = Transition.Item ? Transition.Item->Song.VideoId : std::string();
    if (!*Prepared) {
        // Not fatal: when this track ends, the next one loads the ordinary way (and is skipped
        // there if it really can't play).
        YTM_LOG(LogAudio, Info, "{}: not pre-loaded ({}); it starts after this one ends", VideoId, Prepared->error().ToString());
        Transition.Step = TransitionState::Phase::Failed;
        return;
    }
    Transition.Tracking = (**Prepared)->Tracking;
    Transition.bFromCache = (**Prepared)->bFromCache;
    if (Result<void> Queued = Active->QueueNext(std::move(**Prepared)); !Queued) {
        YTM_LOG(LogAudio, Info, "{}: not queued for a gapless start ({}); it starts after this one ends", VideoId, Queued.error().ToString());
        Transition.Step = TransitionState::Phase::Failed;
        return;
    }
    Transition.Step = TransitionState::Phase::Queued;
}

void PlaybackController::OnTrackChanged() {
    if (Transition.Step != TransitionState::Phase::Queued || Transition.Generation != CurrentGeneration) {
        YTM_LOG(LogAudio, Warning, "Track change without a queued transition; ignored");
        return;
    }
    {
        std::scoped_lock Lock(Mutex);
        if (CurrentGeneration != LoadGeneration.load()) {
            return; // the user asked for something else meanwhile; that load replaces this track
        }
    }
    TransitionState Done = std::move(Transition);
    Transition = {};

    // 1. The finished play: counted up to where its clock stood when the next track became
    //    audible, closed as Completed, its report ended. Exactly once: the player reports no
    //    Ended between the two tracks.
    const std::chrono::milliseconds HandOver = Active->GetHandOverPosition();
    CloseInstanceAt(HandOver);
    if (bReporting && Deps.Reporter) {
        Deps.Reporter->Update(HandOver, false);
        Deps.Reporter->End();
    }
    bReporting = false;
    Active->AdoptNext();

    // 2. The queue follows the audio.
    std::optional<QueueItem> Item = Queue.AdvanceTo(Done.ItemId);
    if (!Item) {
        // Removed from the queue while it faded in: switch the ordinary way to what the queue says now.
        YTM_LOG(LogAudio, Info, "The track that started was removed from the queue; switching to the queue's next one");
        PendingCloseReason = InstanceEndReason::Replaced;
        std::optional<QueueItem> Next = Queue.Next();
        const std::uint64_t Generation = PublishPending(Next);
        LoadAndPlay(std::move(Next), static_cast<int>(Queue.GetItems().size()), Generation, LoadOptions{});
        return;
    }

    // 3. The new play: a new generation (it is the current track now), no Loading state.
    {
        std::scoped_lock Lock(Mutex);
        if (CurrentGeneration != LoadGeneration.load()) {
            return; // a request arrived during the steps above; it replaces this track
        }
        CurrentGeneration = ++LoadGeneration;
        bPendingLoad = false;
        Snapshot.Current = Item;
        Snapshot.LastError.clear();
        Snapshot.LastErrorCode = ErrorCode::None;
        Snapshot.LastErrorVideoId.clear();
    }
    bFromCache = Done.bFromCache;
    bEndHandled = false;
    PendingCloseReason = InstanceEndReason::Skipped;
    const bool bSuppressReport = Item->Source.starts_with("ai:") && !bReportAiPlays.load();
    if (bSuppressReport) {
        YTM_LOG(LogAudio, Info, "{}: AI-queued play not reported (recommendations setting)", Item->Song.VideoId);
    } else if (Deps.Reporter && Done.Tracking) {
        Deps.Reporter->Begin(*Done.Tracking, std::chrono::seconds(Item->Song.DurationSeconds));
        bReporting = true;
    }
    OpenInstance(*Item);
    YTM_LOG(LogAudio, Info, "{}: started {} after the previous track", Item->Song.VideoId, CrossfadeMs.load() > 0 ? "crossfaded" : "gapless");
    Publish();
    PlanPrefetch();
}

void PlaybackController::PreloadLoop(std::stop_token Token) {
    while (!Token.stop_requested()) {
        PreloadJob Job;
        {
            std::unique_lock Lock(Mutex);
            PreloadCv.wait(Lock, Token, [&] { return PendingPreload.has_value(); });
            if (Token.stop_requested()) {
                return;
            }
            Job = std::move(*PendingPreload);
            PendingPreload.reset();
            bPreloadBusy = true;
        }
        auto Prepared = std::make_shared<Result<std::unique_ptr<PreparedTrack>>>(MakeError(ErrorCode::Unknown, "not prepared"));
        if (Job.bCached && Deps.Cache) {
            if (Result<std::shared_ptr<IByteSource>> Source = Deps.Cache->Open(Job.VideoId); Source) {
                *Prepared = Deps.Native->PrepareNextSource(Job.VideoId, std::move(*Source), Deps.Cache->GetLoudnessDb(Job.VideoId));
            } else {
                *Prepared = std::unexpected(Source.error());
            }
            // A cached play reaches YouTube Music history like LoadAndPlay's (ask /player for the stats URLs alone).
            if (*Prepared && Job.bFetchTracking && Deps.Reporter && Deps.FetchTracking && IsOnlineNow()) {
                if (Result<PlaybackTracking> Tracking = Deps.FetchTracking(Job.VideoId); Tracking) {
                    (**Prepared)->Tracking = std::move(*Tracking);
                } else {
                    YTM_LOG(LogAudio, Info, "{}: cached play not reported ({})", Job.VideoId, Tracking.error().ToString());
                }
            }
        } else {
            *Prepared = Deps.Native->PrepareNext(Job.VideoId);
        }
        Post([this, Serial = Job.Serial, Prepared] { OnPreloaded(Serial, Prepared); });
        {
            std::scoped_lock Lock(Mutex);
            bPreloadBusy = false;
        }
        IdleCv.notify_all();
    }
}

} // namespace unsignedhx
