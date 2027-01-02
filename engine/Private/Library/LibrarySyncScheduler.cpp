#include "engine/Public/Library/LibrarySyncScheduler.h"

#include <algorithm>
#include <utility>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

const char* ToString(const SyncTrigger Trigger) {
    switch (Trigger) {
        case SyncTrigger::Manual: return "manual";
        case SyncTrigger::SignIn: return "sign-in";
        case SyncTrigger::AccountSwitch: return "account-switch";
        case SyncTrigger::FirstStart: return "first-start";
        case SyncTrigger::Startup: return "startup";
        case SyncTrigger::Periodic: return "periodic";
        case SyncTrigger::FocusRegained: return "focus";
    }
    return "unknown";
}

bool IsUserFacing(const SyncTrigger Trigger) {
    switch (Trigger) {
        case SyncTrigger::Manual:
        case SyncTrigger::SignIn:
        case SyncTrigger::AccountSwitch:
        case SyncTrigger::FirstStart:
            return true;
        case SyncTrigger::Startup:
        case SyncTrigger::Periodic:
        case SyncTrigger::FocusRegained:
            return false;
    }
    return false;
}

namespace {
    const char* SectionName(const LibrarySection Section) {
        switch (Section) {
            case LibrarySection::Playlist: return "playlist";
            case LibrarySection::PlaylistList: return "playlist list";
            case LibrarySection::Liked: return "liked songs";
            case LibrarySection::Albums: return "albums";
            case LibrarySection::Subscriptions: return "subscriptions";
        }
        return "unknown";
    }
} // namespace

LibrarySyncScheduler::LibrarySyncScheduler(SyncService& InSync, Hooks InHooks) : LibrarySyncScheduler(InSync, std::move(InHooks), Timing{}) {}

LibrarySyncScheduler::LibrarySyncScheduler(SyncService& InSync, Hooks InHooks, const Timing InTiming)
    : Sync(InSync), Callbacks(std::move(InHooks)), Delays(InTiming) {
    NextPeriodicAt = Now() + PeriodicInterval;
}

LibrarySyncScheduler::~LibrarySyncScheduler() {
    Stop();
}

LibrarySyncScheduler::Clock::time_point LibrarySyncScheduler::Now() const {
    return Callbacks.Now ? Callbacks.Now() : Clock::now();
}

void LibrarySyncScheduler::Start() {
    if (Worker.joinable()) {
        return;
    }
    Worker = std::jthread([this](const std::stop_token& Token) { WorkerLoop(Token); });
}

void LibrarySyncScheduler::Stop() {
    if (!Worker.joinable()) {
        return;
    }
    Worker.request_stop();
    WakeUp.notify_all();
    Worker.join();
}

void LibrarySyncScheduler::Poke() {
    {
        std::scoped_lock Lock(Mutex);
        bPoked = true;
    }
    WakeUp.notify_all();
}

// --- Triggers ---

void LibrarySyncScheduler::QueueFullLocked(const SyncTrigger Trigger, const Clock::time_point DueAt, DoneFn Done) {
    if (PendingFull) {
        // One waiting sync serves everyone; a request the user waits on makes it user-facing and immediate.
        if (IsUserFacing(Trigger) && !IsUserFacing(PendingFull->Trigger)) {
            PendingFull->Trigger = Trigger;
        }
        PendingFull->DueAt = std::min(PendingFull->DueAt, DueAt);
        if (Done) {
            PendingFull->Dones.push_back(std::move(Done));
        }
        return;
    }
    PendingFull = FullRequest{.Trigger = Trigger, .DueAt = DueAt, .Dones = {}};
    if (Done) {
        PendingFull->Dones.push_back(std::move(Done));
    }
}

void LibrarySyncScheduler::RequestFullSync(const SyncTrigger Trigger, DoneFn Done) {
    {
        std::scoped_lock Lock(Mutex);
        const bool bNewSession = Trigger == SyncTrigger::SignIn || Trigger == SyncTrigger::AccountSwitch;
        if (bRunning && !bNewSession && !PendingFull) {
            // The running sync answers this request too (its data is as fresh as a new one's).
            if (Done) {
                RunningDones.push_back(std::move(Done));
            }
            return;
        }
        // A sign-in or switch while one runs: that one belongs to the old session or identity.
        QueueFullLocked(Trigger, Now(), std::move(Done));
        YTM_LOG(LogLibrary, Info, "Library sync requested ({})", ToString(Trigger));
    }
    Poke();
}

void LibrarySyncScheduler::OnEngineStarted(const bool bHasCache, const std::chrono::seconds CacheAge) {
    if (!Callbacks.HasSession || !Callbacks.HasSession()) {
        return; // signed out: there is nothing to sync
    }
    std::optional<SyncTrigger> Trigger;
    {
        std::scoped_lock Lock(Mutex);
        if (!bHasCache) {
            Trigger = SyncTrigger::FirstStart;
        } else if (PeriodicInterval.count() > 0 && CacheAge >= PeriodicInterval) {
            if (bAutomaticAllowed) {
                Trigger = SyncTrigger::Startup;
            } else {
                bAutomaticMissed = true;
            }
        } else if (PeriodicInterval.count() > 0) {
            // A fresh cache: the next periodic sync is due when the cache reaches the interval.
            NextPeriodicAt = Now() + std::chrono::duration_cast<Clock::duration>(PeriodicInterval - CacheAge);
        }
    }
    if (Trigger) {
        RequestFullSync(*Trigger);
    } else {
        Poke();
    }
}

void LibrarySyncScheduler::NoteLocalChange(const std::vector<LibraryTarget>& Targets) {
    if (Targets.empty()) {
        return;
    }
    {
        std::scoped_lock Lock(Mutex);
        const Clock::time_point At = Now();
        for (const LibraryTarget& T : Targets) {
            auto [It, bNew] = Pending.try_emplace(T, PendingRefresh{At, At, At + Delays.MutationDebounce});
            if (!bNew) {
                It->second.LastAt = At;
                It->second.DueAt = std::min(At + Delays.MutationDebounce, It->second.FirstAt + Delays.MutationMaxWait);
            }
        }
    }
    Poke();
}

void LibrarySyncScheduler::SetAppActive(const bool bActive) {
    bool bQueued = false;
    {
        std::scoped_lock Lock(Mutex);
        const Clock::time_point At = Now();
        if (!bActive) {
            if (!InactiveSince) {
                InactiveSince = At;
            }
            return;
        }
        const std::optional<Clock::time_point> Since = InactiveSince;
        InactiveSince.reset();
        const bool bAwayLongEnough = Since && At - *Since >= Delays.FocusAway;
        const bool bGapSinceSync = !LastSyncEnd || At - *LastSyncEnd >= Delays.AutoMinGap;
        const bool bSession = Callbacks.HasSession && Callbacks.HasSession();
        if (PeriodicInterval.count() > 0 && bAutomaticAllowed && bSession && bAwayLongEnough && bGapSinceSync && !bRunning && !PendingFull) {
            QueueFullLocked(SyncTrigger::FocusRegained, At + Delays.FocusDebounce, {});
            bQueued = true;
        }
    }
    if (bQueued) {
        Poke();
    }
}

void LibrarySyncScheduler::SetPeriodicInterval(const std::chrono::minutes Interval) {
    {
        std::scoped_lock Lock(Mutex);
        PeriodicInterval = std::max(std::chrono::minutes{0}, Interval);
        NextPeriodicAt = (LastSyncEnd ? *LastSyncEnd : Now()) + PeriodicInterval;
    }
    Poke();
}

void LibrarySyncScheduler::SetAutomaticAllowed(const bool bAllowed) {
    {
        std::scoped_lock Lock(Mutex);
        if (bAutomaticAllowed == bAllowed) {
            return;
        }
        bAutomaticAllowed = bAllowed;
        if (!bAllowed) {
            // One that is waiting but hasn't started waits too.
            if (PendingFull && !IsUserFacing(PendingFull->Trigger) && PendingFull->Dones.empty()) {
                PendingFull.reset();
                bAutomaticMissed = true;
            }
        } else if (std::exchange(bAutomaticMissed, false) && PeriodicInterval.count() > 0) {
            NextPeriodicAt = Now();
        }
    }
    YTM_LOG(LogLibrary, Info, "Automatic library syncs {}", bAllowed ? "on" : "paused (Data Saver)");
    Poke();
}

void LibrarySyncScheduler::DropPendingRefreshes() {
    std::scoped_lock Lock(Mutex);
    Pending.clear();
}

// --- State ---

bool LibrarySyncScheduler::IsSyncing() const {
    std::scoped_lock Lock(Mutex);
    return bRunning;
}

std::optional<SyncTrigger> LibrarySyncScheduler::GetRunningTrigger() const {
    std::scoped_lock Lock(Mutex);
    return bRunning ? std::optional(RunningTrigger) : std::nullopt;
}

std::size_t LibrarySyncScheduler::GetPendingRefreshCount() const {
    std::scoped_lock Lock(Mutex);
    return Pending.size();
}

std::optional<SyncTrigger> LibrarySyncScheduler::GetPendingFullSync() const {
    std::scoped_lock Lock(Mutex);
    return PendingFull ? std::optional(PendingFull->Trigger) : std::nullopt;
}

std::optional<LibrarySyncScheduler::Clock::time_point> LibrarySyncScheduler::GetNextDue() const {
    std::scoped_lock Lock(Mutex);
    return NextDueLocked();
}

std::optional<LibrarySyncScheduler::Clock::time_point> LibrarySyncScheduler::NextDueLocked() const {
    std::optional<Clock::time_point> Next;
    const auto Consider = [&Next](const Clock::time_point At) { Next = Next ? std::min(*Next, At) : At; };
    if (PendingFull) {
        Consider(PendingFull->DueAt);
    }
    for (const auto& [Target, P] : Pending) {
        Consider(P.DueAt);
    }
    if (PeriodicInterval.count() > 0) {
        Consider(NextPeriodicAt);
    }
    return Next;
}

// --- Running ---

int LibrarySyncScheduler::RunDue(const std::stop_token& Token) {
    int Ran = 0;
    while (!Token.stop_requested()) {
        std::unique_lock Lock(Mutex);
        const Clock::time_point At = Now();
        if (PeriodicInterval.count() > 0 && At >= NextPeriodicAt) {
            NextPeriodicAt = At + PeriodicInterval;
            if (!bAutomaticAllowed) {
                bAutomaticMissed = true;
            } else if (!PendingFull && Callbacks.HasSession && Callbacks.HasSession()) {
                QueueFullLocked(SyncTrigger::Periodic, At, {});
            }
        }

        if (PendingFull && PendingFull->DueAt <= At) {
            FullRequest Job = std::move(*PendingFull);
            PendingFull.reset();
            if (!Callbacks.HasSession || !Callbacks.HasSession()) {
                Lock.unlock();
                const Result<int> Skipped = MakeError(ErrorCode::NotSignedIn, "sign in to sync your library");
                if (Callbacks.OnFinished) {
                    Callbacks.OnFinished(Job.Trigger, Skipped); // a UI that showed "syncing" stops showing it
                }
                for (const DoneFn& Done : Job.Dones) {
                    Done(Skipped);
                }
                ++Ran;
                continue;
            }
            bRunning = true;
            RunningTrigger = Job.Trigger;
            const Clock::time_point StartedAt = At;
            Lock.unlock();

            YTM_LOG(LogLibrary, Info, "Library sync starting ({})", ToString(Job.Trigger));
            Result<int> Outcome = Sync.RunOnce(Token, [this, Trigger = Job.Trigger](const SyncProgress& P) {
                if (Callbacks.OnProgress) {
                    Callbacks.OnProgress(Trigger, P);
                }
            });
            if (!Outcome) {
                YTM_LOG(LogLibrary, Warning, "Library sync ({}) failed: {}", ToString(Job.Trigger), Outcome.error().ToString());
            }

            Lock.lock();
            bRunning = false;
            const Clock::time_point EndedAt = Now();
            LastSyncEnd = EndedAt;
            if (PeriodicInterval.count() > 0) {
                NextPeriodicAt = EndedAt + PeriodicInterval;
            }
            if (Outcome) {
                // Edits made before this sync started are in what it fetched.
                std::erase_if(Pending, [StartedAt](const auto& Entry) { return Entry.second.LastAt < StartedAt; });
            }
            std::vector<DoneFn> Dones = std::move(Job.Dones);
            for (DoneFn& D : RunningDones) {
                Dones.push_back(std::move(D));
            }
            RunningDones.clear();
            Lock.unlock();
            if (Callbacks.OnFinished) {
                Callbacks.OnFinished(Job.Trigger, Outcome);
            }
            for (const DoneFn& Done : Dones) {
                Done(Outcome);
            }
            ++Ran;
            continue;
        }

        // The most overdue targeted refresh.
        auto Due = Pending.end();
        for (auto It = Pending.begin(); It != Pending.end(); ++It) {
            if (It->second.DueAt <= At && (Due == Pending.end() || It->second.DueAt < Due->second.DueAt)) {
                Due = It;
            }
        }
        if (Due == Pending.end()) {
            break;
        }
        const LibraryTarget Target = Due->first;
        Pending.erase(Due);
        if (!Callbacks.HasSession || !Callbacks.HasSession()) {
            continue;
        }
        Lock.unlock();

        Result<RefreshOutcome> Outcome = Sync.RefreshTarget(Target, Token);
        if (Outcome) {
            YTM_LOG(LogLibrary, Info, "Refreshed {} after an edit ({} requests, {})", SectionName(Target.Section), Outcome->Requests,
                    Outcome->bChanged ? "the server's copy differed" : "unchanged");
            if (!Outcome->FollowUps.empty()) {
                std::scoped_lock Again(Mutex);
                const Clock::time_point FollowAt = Now();
                for (const LibraryTarget& Next : Outcome->FollowUps) {
                    Pending.try_emplace(Next, PendingRefresh{FollowAt, FollowAt, FollowAt});
                }
            }
        } else {
            YTM_LOG(LogLibrary, Warning, "Refreshing {} after an edit failed: {}", SectionName(Target.Section), Outcome.error().ToString());
        }
        if (Callbacks.OnRefreshed) {
            Callbacks.OnRefreshed(Target, Outcome);
        }
        ++Ran;
    }
    return Ran;
}

void LibrarySyncScheduler::WorkerLoop(const std::stop_token& Token) {
    while (!Token.stop_requested()) {
        (void)RunDue(Token);
        std::unique_lock Lock(Mutex);
        if (bPoked) {
            bPoked = false;
            continue; // something arrived while we ran: look again
        }
        const std::optional<Clock::time_point> Next = NextDueLocked();
        if (!Next) {
            (void)WakeUp.wait(Lock, Token, [this] { return bPoked; });
        } else {
            // The scheduler's clock is steady_clock in production; with a test clock, re-check often.
            const Clock::time_point WakeAt = Callbacks.Now ? Clock::now() + std::chrono::milliseconds{20} : *Next;
            (void)WakeUp.wait_until(Lock, Token, WakeAt, [this] { return bPoked; });
        }
        bPoked = false;
    }
}

} // namespace unsignedhx
