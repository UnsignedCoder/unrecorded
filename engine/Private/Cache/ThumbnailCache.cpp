#include "engine/Public/Cache/ThumbnailCache.h"

#include <algorithm>
#include <fstream>
#include <regex>
#include <vector>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

ThumbnailCache::ThumbnailCache(std::filesystem::path InDirectory, FetchFn InFetch, const std::uint64_t InMaxDiskBytes, const std::size_t InMaxMemoryBytes)
    : Directory(std::move(InDirectory)), Fetch(std::move(InFetch)), MaxDiskBytes(InMaxDiskBytes), MaxMemoryBytes(InMaxMemoryBytes) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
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
    if (std::filesystem::exists(File, Ec)) {
        std::ifstream In(File, std::ios::binary);
        Bytes.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        std::filesystem::last_write_time(File, std::filesystem::file_time_type::clock::now(), Ec); // LRU touch
    } else {
        Result<std::string> Fetched = Fetch(Sized, Token);
        if (!Fetched) {
            return Fetched;
        }
        if (Fetched->size() > 8 * 1024 * 1024) {
            return MakeError(ErrorCode::InvalidArgument, "thumbnail implausibly large");
        }
        Bytes = std::move(*Fetched);
        std::filesystem::path Temp = File;
        Temp += ".tmp";
        {
            std::ofstream Out(Temp, std::ios::binary | std::ios::trunc);
            Out.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
        }
        std::filesystem::rename(Temp, File, Ec);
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

void ThumbnailCache::TrimDisk() {
    std::error_code Ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> Files;
    std::uint64_t Total = 0;
    for (const auto& Item : std::filesystem::directory_iterator(Directory, Ec)) {
        if (Item.path().extension() == ".img") {
            Total += Item.file_size(Ec);
            Files.emplace_back(Item.last_write_time(Ec), Item.path());
        }
    }
    std::ranges::sort(Files);
    for (const auto& [Time, Path] : Files) {
        if (Total <= MaxDiskBytes) {
            break;
        }
        Total -= std::filesystem::file_size(Path, Ec);
        std::filesystem::remove(Path, Ec);
    }
}

} // namespace unsignedhx
