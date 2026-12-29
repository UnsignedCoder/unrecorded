#include "engine/Public/Core/Paths.h"

#include <initializer_list>

#include "engine/Private/Core/PathsPlatform.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/SafeFs.h"

// The portable half of Paths: roots, the rename migration and folder creation. Known folders, the
// environment and drive checks are in Private/Platform/<Platform>/Paths.cpp (ADR-0251).

namespace unsignedhx {

std::filesystem::path Paths::DataDir;
std::filesystem::path Paths::LocalDir;
std::filesystem::path Paths::NoBackupDir;
std::filesystem::path Paths::CacheDir;
bool Paths::bRootsInjected = false;
std::vector<std::string> Paths::MigrationReport;

namespace {
    /** UTF-8 text of a path for log lines (std::filesystem::path::string() throws on unmappable characters). */
    constexpr auto ToUtf8 = &FsNoThrow::ToUtf8;

    /** Registers the roots with SafeFs and creates every folder below them. */
    Result<void> CreateFolders(const std::initializer_list<std::filesystem::path> Roots, const std::initializer_list<std::filesystem::path> Folders) {
        // Everything below the roots must be link-free for SafeFs (M0-10); the roots themselves
        // and their parents are the user's (or the platform's) business.
        for (const std::filesystem::path& Root : Roots) {
            SafeFs::AddTrustedRoot(Root);
        }
        for (const std::filesystem::path& Dir : Folders) {
            std::error_code Ec;
            std::filesystem::create_directories(Dir, Ec);
            if (Ec) {
                return MakeError(ErrorCode::IoError, "Paths: cannot create " + ToUtf8(Dir) + ": " + Ec.message());
            }
        }
        return {};
    }
} // namespace

Paths::Migration Paths::MigrateLegacyFolder(const std::filesystem::path& Legacy, const std::filesystem::path& Current, std::string& OutDetail) {
    std::error_code Ec;
    OutDetail.clear();
    if (!std::filesystem::exists(std::filesystem::symlink_status(Legacy, Ec))) {
        return Migration::NothingToMigrate;
    }
    // A planted junction at the old name would otherwise become our data folder, pointing anywhere.
    if (SafeFs::IsReparsePoint(Legacy)) {
        OutDetail = "Not migrating " + ToUtf8(Legacy) + ": it is a junction or symlink; using " + ToUtf8(Current);
        return Migration::SkippedReparsePoint;
    }
    if (!std::filesystem::is_directory(Legacy, Ec)) {
        return Migration::NothingToMigrate; // a stray file with the old name is not our data
    }

    if (std::filesystem::exists(std::filesystem::symlink_status(Current, Ec))) {
        const bool bEmptyDirectory = !SafeFs::IsReparsePoint(Current) && std::filesystem::is_directory(Current, Ec) && std::filesystem::is_empty(Current, Ec) && !Ec;
        if (!bEmptyDirectory) {
            // Both hold data: merging could mix two accounts' caches and keys. Keep the new one.
            OutDetail = "Both " + ToUtf8(Legacy) + " and " + ToUtf8(Current) + " exist: not merging, using the new folder; the old one is left untouched";
            return Migration::KeptCurrent;
        }
        std::filesystem::remove(Current, Ec);
        if (Ec) {
            OutDetail = "Couldn't replace the empty " + ToUtf8(Current) + " (" + Ec.message() + "): using " + ToUtf8(Legacy) + " this run";
            return Migration::UsingLegacy;
        }
    }

    // A rename by handle (never a copy): atomic on one volume; across volumes (folder redirection)
    // or with files in use it fails, and nothing is half-moved. The folder is opened without
    // following a link and checked through that handle, so a junction swapped in after the check
    // above is refused too (SafeFs, M0-10).
    if (Result<void> Moved = SafeFs::Rename(Legacy, Current, false); !Moved) {
        if (Moved.error().Code == ErrorCode::InvalidState && SafeFs::IsReparsePoint(Legacy)) {
            OutDetail = "Not migrating " + ToUtf8(Legacy) + ": it is a junction or symlink; using " + ToUtf8(Current);
            return Migration::SkippedReparsePoint;
        }
        OutDetail = "Couldn't move " + ToUtf8(Legacy) + " to " + ToUtf8(Current) + " (" + Moved.error().Message + "): using the old folder this run, retrying next start";
        return Migration::UsingLegacy;
    }
    OutDetail = "Moved " + ToUtf8(Legacy) + " to " + ToUtf8(Current);
    return Migration::Moved;
}

const std::vector<std::string>& Paths::GetMigrationReport() { return MigrationReport; }

Result<void> Paths::Initialise() {
    if (bRootsInjected) {
        // Android: the roots came from the platform (InitialiseRoots); nothing to look up.
        return CreateFolders({DataDir, NoBackupDir, CacheDir}, {DataDir, NoBackupDir, CacheDir, GetLogsDir(), GetSkinsDir(), GetThemesDir()});
    }
    MigrationReport.clear();
    if (const std::filesystem::path Override = PathsPlatform::ReadHomeOverride(); !Override.empty()) {
        if (Result<void> Valid = PathsPlatform::ValidateHomeOverride(Override); !Valid) {
            return Valid;
        }
        DataDir = Override / "roaming";
        LocalDir = Override / "local";
    } else {
        Result<PathsPlatform::DefaultBases> Bases = PathsPlatform::ResolveDefaultBases();
        if (!Bases) {
            return std::unexpected(Bases.error());
        }
        // The rename to Unrecorded (9.11.4): move each old folder once; never merge.
        const auto Resolve = [](const std::filesystem::path& Base) {
            const std::filesystem::path Current = Base / FsNoThrow::FromUtf8(FolderName);
            const std::filesystem::path Legacy = Base / FsNoThrow::FromUtf8(LegacyFolderName);
            std::string Detail;
            const Migration Outcome = MigrateLegacyFolder(Legacy, Current, Detail);
            if (!Detail.empty()) {
                MigrationReport.push_back(std::move(Detail));
            }
            return Outcome == Migration::UsingLegacy ? Legacy : Current;
        };
        DataDir = Resolve(Bases->Roaming);
        LocalDir = Resolve(Bases->Local);
    }

    if (DataDir.empty() || LocalDir.empty()) {
        return MakeError(ErrorCode::IoError, "Paths: could not resolve the user profile folders");
    }
    NoBackupDir = DataDir;
    CacheDir = LocalDir / "cache";
    return CreateFolders({DataDir, LocalDir}, {DataDir, LocalDir, GetLogsDir(), GetCacheDir(), GetSkinsDir(), GetThemesDir()});
}

Result<void> Paths::InitialiseRoots(const std::filesystem::path& Data, const std::filesystem::path& NoBackup, const std::filesystem::path& Cache) {
    for (const std::filesystem::path* Root : {&Data, &NoBackup, &Cache}) {
        if (Root->empty() || !Root->is_absolute()) {
            return MakeError(ErrorCode::InvalidArgument, "Paths::InitialiseRoots needs three absolute folders");
        }
    }
    MigrationReport.clear();
    DataDir = Data.lexically_normal();
    LocalDir = DataDir; // logs live under the data root (files/logs)
    NoBackupDir = NoBackup.lexically_normal();
    CacheDir = Cache.lexically_normal();
    bRootsInjected = true;
    return Initialise();
}

bool Paths::HasInjectedRoots() { return bRootsInjected; }

void Paths::ClearInjectedRoots() {
    bRootsInjected = false;
    DataDir.clear();
    LocalDir.clear();
    NoBackupDir.clear();
    CacheDir.clear();
}

const std::filesystem::path& Paths::GetDataDir() { return DataDir; }
const std::filesystem::path& Paths::GetLocalDir() { return LocalDir; }
const std::filesystem::path& Paths::GetNoBackupDir() { return NoBackupDir; }
std::filesystem::path Paths::GetLogsDir() { return LocalDir / "logs"; }
std::filesystem::path Paths::GetCacheDir() { return CacheDir.empty() ? LocalDir / "cache" : CacheDir; }
std::filesystem::path Paths::GetAudioCacheDir() { return bRootsInjected ? NoBackupDir / "cache" / "audio" : GetCacheDir() / "audio"; }
std::filesystem::path Paths::GetSkinsDir() { return DataDir / "skins"; }
std::filesystem::path Paths::GetThemesDir() { return DataDir / "themes"; }
std::filesystem::path Paths::GetSettingsFile() { return DataDir / "settings.json"; }

} // namespace unsignedhx
