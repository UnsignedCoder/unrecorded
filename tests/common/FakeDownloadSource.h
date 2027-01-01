#pragma once
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/Public/Cache/OfflineDownloader.h"

namespace unsignedhx::Testing {
    /** A complete track in memory as a download source. */
    inline DownloadSource SourceOf(std::vector<std::uint8_t> Bytes, const int Itag = 140, std::string Version = "v1") {
        auto Shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(Bytes));
        DownloadSource Source;
        Source.Id = {.Itag = Itag, .TotalBytes = Shared->size(), .Version = std::move(Version)};
        Source.Read = [Shared](const std::uint64_t Offset, const std::span<std::byte> Out) -> Result<std::size_t> {
            if (Offset >= Shared->size()) {
                return std::size_t{0};
            }
            const std::size_t Count = std::min<std::size_t>(Out.size(), Shared->size() - static_cast<std::size_t>(Offset));
            std::memcpy(Out.data(), Shared->data() + Offset, Count);
            return Count;
        };
        return Source;
    }
} // namespace unsignedhx::Testing
