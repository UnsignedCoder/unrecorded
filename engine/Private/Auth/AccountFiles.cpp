#include "engine/Public/Auth/AccountFiles.h"

#include <string>
#include <system_error>

#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

AccountFiles AccountFiles::For(const std::string_view Suffix, const std::filesystem::path& DataDir, const std::filesystem::path& CacheDir) {
    const std::string S(Suffix);
    return AccountFiles{
        .Metadata = DataDir / ("metadata" + S + ".json"),
        .Queue = DataDir / ("queue" + S + ".json"),
        .Listening = DataDir / ("listening" + S + ".db"),
        .Pages = CacheDir / ("pages" + S + ".json"),
        .Details = CacheDir / ("details" + S + ".json"),
    };
}

std::vector<std::filesystem::path> AccountFiles::AllForRemoval() const {
    std::vector<std::filesystem::path> Out = {Metadata, Queue, Listening, Pages, Details};
    Out.push_back(std::filesystem::path(Listening) += "-wal");
    Out.push_back(std::filesystem::path(Listening) += "-shm");
    Out.push_back(std::filesystem::path(Queue) += ".corrupt");
    // HistoryRecorder's quarantined and pre-migration copies: "<listening file>.<...>" ending in
    // one of these (the same rule HistoryRecorder::DeleteAll uses for the user's own history).
    const std::wstring Base = Listening.filename().wstring() + L".";
    FsNoThrow::ForEachEntry(Listening.parent_path(), [&](const std::filesystem::directory_entry& Item) {
        const std::wstring Name = Item.path().filename().wstring();
        if (!Name.starts_with(Base)) {
            return;
        }
        if (Name.ends_with(L".bak") || Name.ends_with(L".corrupt") || Name.ends_with(L".corrupt-wal") || Name.ends_with(L".corrupt-shm")) {
            Out.push_back(Item.path());
        }
    });
    return Out;
}

int AccountFiles::DeleteAll() const {
    int Deleted = 0;
    for (const std::filesystem::path& File : AllForRemoval()) {
        std::error_code Ec;
        const std::filesystem::file_status Status = std::filesystem::symlink_status(File, Ec);
        if (Ec || !std::filesystem::exists(Status)) {
            continue;
        }
        if (std::filesystem::is_symlink(Status) || !std::filesystem::is_regular_file(Status)) {
            continue; // never follow (or remove) a link or anything that isn't a plain file
        }
        if (std::filesystem::remove(File, Ec)) {
            ++Deleted;
        } else if (Ec) {
            YTM_LOG(LogAuth, Warning, "Could not delete a removed account's file: {}", Ec.message());
        }
    }
    return Deleted;
}

} // namespace unsignedhx
