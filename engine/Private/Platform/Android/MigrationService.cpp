#include "engine/Public/Migration/MigrationService.h"

// Android: the Spotify migration and two-way sync are not compiled (ADR-0262, ROADMAP 14.1.8).
// MigrationService.cpp, the Spotify client and export reader, the matcher, the job, the planner
// and the OAuth loopback listener stay out of the Android library; Engine::Migration() still
// returns a service so the engine API is the same on every platform, and this one refuses every
// command. The mobile UI has no migration page (it is done on the desktop).

namespace unsignedhx {

namespace {
    std::unexpected<Error> Unavailable() { return MakeError(ErrorCode::InvalidState, "the Spotify migration is not available on Android (ADR-0262)"); }
} // namespace

struct MigrationService::Impl {};

MigrationService::MigrationService(MigrationServiceOptions InOptions) : Pimpl(std::make_unique<Impl>()) { (void)InOptions; }
MigrationService::~MigrationService() = default;

MigrationSnapshot MigrationService::GetSnapshot() const { return {}; }

void MigrationService::ConnectSpotify(const std::string&, std::uint16_t, std::function<bool(const std::string&)>, std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::CancelConnect() {}
void MigrationService::DisconnectSpotify(std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::LoadFromSpotify(std::function<void(Result<MigrationSourceSummary>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::ImportExport(std::vector<std::filesystem::path>, std::function<void(Result<MigrationSourceSummary>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::StartMigration(const MigrationSelection&, std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::Pause() {}
void MigrationService::Resume() {}
void MigrationService::Cancel() {}
void MigrationService::ClearJob() {}
std::vector<MigrationReviewItem> MigrationService::GetReviewItems(std::size_t) const { return {}; }
Result<void> MigrationService::ResolveReview(const std::string&, const std::string&) { return Unavailable(); }
void MigrationService::SearchForReview(const std::string&, const std::string&, std::function<void(Result<std::vector<MatchCandidate>>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::ApplyReview() {}
void MigrationService::PreviewSyncSetup(SyncStartMode, std::vector<SyncPairSetup>, std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::ConfirmSyncSetup(std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::DiscardSyncSetup() {}
void MigrationService::SetSyncEnabled(bool) {}
void MigrationService::SetPollMinutes(int) {}
void MigrationService::SyncNow(std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::PreviewSyncNow(std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::ResolvePending(const std::string&, bool, std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::UndoLastSync(const std::string&, std::function<void(Result<void>)> Done) {
    if (Done) {
        Done(Unavailable());
    }
}
void MigrationService::RemovePair(const std::string&) {}

} // namespace unsignedhx
