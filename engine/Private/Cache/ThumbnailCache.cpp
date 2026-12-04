#include "engine/Public/Cache/ThumbnailCache.h"

#include <algorithm>
#include <fstream>
#include <regex>
#include <span>
#include <vector>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"
#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

ThumbnailCache::ThumbnailCache(std::filesystem::path InDirectory, FetchFn InFetch, const std::uint64_t InMaxDiskBytes, const std::size_t InMaxMemoryBytes)
    : Directory(std::move(InDirectory)), Fetch(std::move(InFetch)), MaxDiskBytes(InMaxDiskBytes), MaxMemoryBytes(InMaxMemoryBytes) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    // The sweep and trim delete by name: never inside a junctioned folder (M0-10). Writes are
    // refused there too (WriteFileAtomic), so the cache simply stays memory-only.
    if (Result<void> Links = SafeFs::RefuseLinks(Directory); !Links) {
        YTM_LOG(LogCache, Warning, "Thumbnail disk cache disabled: {}", Links.error().ToString());
        return;
    }
    // Crash leftovers: a `.img.tmp` is never read, so it would sit there forever.
    std::vector<std::filesystem::path> Temps;
    FsNoThrow::ForEachEntry(Directory, [&](const std::filesystem::directory_entry& Item) {
        if (Item.path().extension() == ".tmp") {
            Temps.push_back(Item.path());
        }
    });
    for (const std::filesystem::path& Temp : Temps) {
        std::filesystem::remove(Temp, Ec);
    }
    std::scoped_lock Lock(DiskMutex);
    TrimDiskLocked();
}

bool ThumbnailCache::IsAllowedHost(const std::string& Url) {
    constexpr std::string_view Scheme = "https://";
    if (!Url.starts_with(Scheme)) {
        return false;
    }
    std::string_view Rest = std::string_view(Url).substr(Scheme.size());
    const std::string_view Host = Rest.substr(0, Rest.find_first_of("/?#:@"));
    if (Rest.find('@') < Rest.find('/')) {
        return false; // userinfo tricks
    }
    const auto IsOrEndsWith = [Host](const std::string_view Root) {
        return Host == Root || (Host.size() > Root.size() && Host.ends_with(Root) && Host[Host.size() - Root.size() - 1] == '.');
    };
    return IsOrEndsWith("googleusercontent.com") || IsOrEndsWith("ytimg.com") || IsOrEndsWith("ggpht.com");
}

std::string ThumbnailCache::SizedUrl(const std::string& Url, const int SizePx) {
    if (SizePx <= 0) {
        return Url;
    }
    // googleusercontent / ggpht: trailing "=w120-h120-l90-rj" (or "=s120"). Replace the w/h/s parts.
    static const std::regex SizeSuffix(R"(=(?:w\d+-h\d+|s\d+)([-a-z0-9]*)$)");
    if (Url.find("googleusercontent.com") != std::string::npos || Url.find("ggpht.com") != std::string::npos) {
        if (std::regex_search(Url, SizeSuffix)) {
            return std::regex_replace(Url, SizeSuffix, "=w" + std::to_string(SizePx) + "-h" + std::to_string(SizePx) + "$1");
        }
        return Url + "=w" + std::to_string(SizePx) + "-h" + std::to_string(SizePx);
    }
    return Url; // ytimg variants are chosen by the parser (best thumbnail); leave as-is
}

Result<std::string> ThumbnailCache::Get(const std::string& Url, const int SizePx, const std::stop_token& Token) {
    if (!IsAllowedHost(Url)) {
        return MakeError(ErrorCode::InvalidArgument, "thumbnail host not allowed");
    }
    const std::string Sized = SizedUrl(Url, SizePx);
    const std::string Key = Hash::ToHex(Hash::Sha256(Sized));
    {
        std::scoped_lock Lock(Mutex);
        if (const auto It = Memory.find(Key); It != Memory.end()) {
            MemoryOrder.splice(MemoryOrder.begin(), MemoryOrder, It->second.second);
            return It->second.first;
        }
    }

    const std::filesystem::path File = Directory / (Key + ".img");
    std::string Bytes;
    std::error_code Ec;
    if (std::ifstream In(File, std::ios::binary); In) {
        Bytes.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
    }
    if (!Bytes.empty()) {
        std::filesystem::last_write_time(File, std::filesystem::file_time_type::clock::now(), Ec); // LRU touch
    } else {
        // Missing, or trimmed between listing and reading: fetch again rather than serve an empty image.
        Result<std::string> Fetched = Fetch(Sized, Token);
        if (!Fetched) {
            return Fetched;
        }
        if (Fetched->size() > 8 * 1024 * 1024) {
            return MakeError(ErrorCode::InvalidArgument, "thumbnail implausibly large");
        }
        Bytes = std::move(*Fetched);
        const std::span<const std::uint8_t> Data(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size());
        if (Result<void> Written = WriteFileAtomic(File, Data); Written) {
            std::scoped_lock DiskLock(DiskMutex);
            DiskBytes += Bytes.size();
            if (DiskBytes > MaxDiskBytes) {
                TrimDiskLocked();
            }
        } else {
            YTM_LOG(LogCache, Warning, "Thumbnail not cached on disk: {}", Written.error().ToString());
        }
    }

    std::scoped_lock Lock(Mutex);
    if (Bytes.size() <= MaxMemoryBytes / 4 && !Memory.contains(Key)) {
        MemoryOrder.push_front(Key);
        Memory.emplace(Key, std::make_pair(Bytes, MemoryOrder.begin()));
        MemoryBytes += Bytes.size();
        while (MemoryBytes > MaxMemoryBytes && !MemoryOrder.empty()) {
            const auto Victim = Memory.find(MemoryOrder.back());
            MemoryBytes -= Victim->second.first.size();
            Memory.erase(Victim);
            MemoryOrder.pop_back();
        }
    }
    return Bytes;
}

bool ThumbnailCache::Holds(const std::string& Url, const int SizePx) const {
    if (!IsAllowedHost(Url)) {
        return false;
    }
    const std::string Key = Hash::ToHex(Hash::Sha256(SizedUrl(Url, SizePx)));
    {
        std::scoped_lock Lock(Mutex);
        if (Memory.contains(Key)) {
            return true;
        }
    }
    std::error_code Ec;
    const std::uintmax_t Size = std::filesystem::file_size(Directory / (Key + ".img"), Ec);
    return !Ec && Size > 0;
}

void ThumbnailCache::TrimDisk() {
    std::scoped_lock Lock(DiskMutex);
    TrimDiskLocked();
}

std::uint64_t ThumbnailCache::GetDiskBytes() const {
    std::scoped_lock Lock(DiskMutex);
    return DiskBytes;
}

void ThumbnailCache::TrimDiskLocked() {
    std::error_code Ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> Files;
    std::uint64_t Total = 0;
    FsNoThrow::ForEachEntry(Directory, [&](const std::filesystem::directory_entry& Item) {
        if (Item.path().extension() != ".img") {
            return;
        }
        // On failure file_size returns uintmax_t(-1), which would wrap Total: skip the file.
        const std::uintmax_t Size = Item.file_size(Ec);
        if (Ec) {
            return;
        }
        const std::filesystem::file_time_type Time = Item.last_write_time(Ec);
        if (Ec) {
            return;
        }
        Total += Size;
        Files.emplace_back(Time, Item.path());
    });
    std::ranges::sort(Files);
    for (const auto& [Time, Path] : Files) {
        if (Total <= MaxDiskBytes) {
            break;
        }
        const std::uintmax_t Size = std::filesystem::file_size(Path, Ec);
        if (!Ec && std::filesystem::remove(Path, Ec)) {
            Total -= std::min<std::uint64_t>(Total, Size);
        }
    }
    DiskBytes = Total;
}

} // namespace unsignedhx
