#include "engine/Public/Cache/PageCache.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

namespace {
    /** Upper bounds per page on load: YTM pages are far smaller; anything bigger is not ours. */
    constexpr std::size_t MaxShelvesPerPage = 80;
    constexpr std::size_t MaxItemsPerShelf = 400;

    /** Serialised size of one page entry (the bound the cache enforces). */
    std::size_t SizeOf(const nlohmann::json& Entry) {
        return Entry.dump().size();
    }

    nlohmann::json EntryJson(const std::string& Key, const CachedShelfPage& Page) {
        return {{"key", Key}, {"saved_at_ms", Page.SavedAtMs}, {"page", ToJson(Page.Page)}};
    }

    bool WithinBounds(const ShelfPage& Page) {
        if (Page.Shelves.size() > MaxShelvesPerPage) {
            return false;
        }
        return std::ranges::all_of(Page.Shelves, [](const Shelf& S) { return S.Cards.size() <= MaxItemsPerShelf && S.Tracks.size() <= MaxItemsPerShelf; });
    }
} // namespace

std::string PageCache::KeyOf(const std::string& BrowseId, const std::string& Params) {
    return Params.empty() ? BrowseId : BrowseId + "|" + Params;
}

Result<std::map<std::string, CachedShelfPage>> PageCache::Parse(const std::string_view Text) {
    if (Text.size() > MaxFileBytes) {
        return MakeError(ErrorCode::InvalidArgument, "page cache file is too large");
    }
    // Pages nest about 8 levels deep (page > shelves > shelf > cards > card > artists > artist).
    Result<nlohmann::json> Json = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxFileBytes});
    if (!Json) {
        return std::unexpected(Json.error());
    }
    if (!Json->is_object()) {
        return MakeError(ErrorCode::SchemaViolation, "page cache is not an object");
    }
    const auto Version = Json->find("version");
    if (Version == Json->end() || !Version->is_number_integer() || Version->get<std::int64_t>() != FormatVersion) {
        return MakeError(ErrorCode::SchemaViolation, "page cache has another version");
    }
    const auto List = Json->find("entries");
    if (List == Json->end() || !List->is_array() || List->size() > MaxEntries) {
        return MakeError(ErrorCode::SchemaViolation, "page cache entries missing or too many");
    }
    std::map<std::string, CachedShelfPage> Out;
    for (const nlohmann::json& Entry : *List) {
        if (!Entry.is_object()) {
            return MakeError(ErrorCode::SchemaViolation, "page cache entry is not an object");
        }
        const auto Key = Entry.find("key");
        const auto Saved = Entry.find("saved_at_ms");
        const auto Page = Entry.find("page");
        if (Key == Entry.end() || !Key->is_string() || Key->get_ref<const std::string&>().empty() || Key->get_ref<const std::string&>().size() > MaxKeyBytes ||
            Saved == Entry.end() || !Saved->is_number_integer() || Saved->get<std::int64_t>() < 0 || Page == Entry.end() || !Page->is_object()) {
            return MakeError(ErrorCode::SchemaViolation, "page cache entry is malformed");
        }
        CachedShelfPage Value{ShelfPageFromJson(*Page), Saved->get<std::int64_t>()};
        if (!WithinBounds(Value.Page)) {
            return MakeError(ErrorCode::SchemaViolation, "page cache entry is out of bounds");
        }
        Out[Key->get<std::string>()] = std::move(Value);
    }
    return Out;
}

std::uint64_t PageCache::BeginRebind(std::filesystem::path File) {
    std::scoped_lock Lock(Mutex);
    Path = std::move(File);
    Entries.clear();
    bLoadPending = !Path.empty();
    return ++Epoch;
}

std::size_t PageCache::FinishLoad(const std::uint64_t ForEpoch) {
    std::filesystem::path File;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch != ForEpoch) {
            return 0; // rebound since; that binding loads its own file
        }
        File = Path;
    }
    // Whatever happens below, waiting readers are released at the end.
    std::map<std::string, CachedShelfPage> Loaded;
    std::error_code Ec;
    const std::uintmax_t Size = File.empty() ? 0 : std::filesystem::file_size(File, Ec);
    if (File.empty() || Ec) {
        // No pages cached for this identity yet.
    } else if (Size > MaxFileBytes) {
        YTM_LOG(LogCache, Warning, "Page cache ignored: {} bytes is over the {} byte bound", Size, MaxFileBytes);
    } else {
        std::ifstream In(File, std::ios::binary);
        const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        if (Result<std::map<std::string, CachedShelfPage>> Parsed = Parse(Text); Parsed) {
            Loaded = std::move(*Parsed);
        } else {
            YTM_LOG(LogCache, Warning, "Page cache ignored: {}", Parsed.error().ToString());
        }
    }
    std::size_t Count = 0;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch == ForEpoch) {
            Entries = std::move(Loaded);
            Count = Entries.size();
            bLoadPending = false;
            if (Count > 0) {
                YTM_LOG(LogCache, Info, "Page cache: {} pages from disk", Count);
            }
        }
    }
    Loaded.clear();
    LoadDone.notify_all();
    return Count;
}

std::size_t PageCache::Rebind(std::filesystem::path File) {
    return FinishLoad(BeginRebind(std::move(File)));
}

std::optional<CachedShelfPage> PageCache::Get(const std::string& Key) const {
    std::unique_lock Lock(Mutex);
    // The startup load runs on a worker: a reader that comes first waits for it (bounded by the
    // file size bound; a few milliseconds in a release build), so the first Home gets its copy.
    if (bLoadPending && !LoadDone.wait_for(Lock, std::chrono::seconds{2}, [this] { return !bLoadPending; })) {
        return std::nullopt;
    }
    const auto It = Entries.find(Key);
    if (It == Entries.end()) {
        return std::nullopt;
    }
    return It->second;
}

std::uint64_t PageCache::GetEpoch() const {
    std::scoped_lock Lock(Mutex);
    return Epoch;
}

std::size_t PageCache::Size() const {
    std::scoped_lock Lock(Mutex);
    return Entries.size();
}

bool PageCache::Put(const std::string& Key, const ShelfPage& Page, const std::int64_t NowMs, const std::uint64_t ExpectedEpoch) {
    if (Key.empty() || Key.size() > MaxKeyBytes || !WithinBounds(Page)) {
        return false;
    }
    CachedShelfPage Value{Page, NowMs};
    if (SizeOf(EntryJson(Key, Value)) > MaxPageBytes) {
        YTM_LOG(LogCache, Debug, "Page '{}' not cached: over {} bytes", Key, MaxPageBytes);
        return false;
    }
    std::scoped_lock Writing(WriteMutex);
    std::filesystem::path File;
    std::map<std::string, CachedShelfPage> Snapshot;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch != ExpectedEpoch) {
            return false; // the account changed while the page was loading
        }
        Entries[Key] = std::move(Value);
        // Count bound: the least recently fetched pages go first.
        while (Entries.size() > MaxEntries) {
            const auto Oldest = std::min_element(Entries.begin(), Entries.end(), [](const auto& A, const auto& B) { return A.second.SavedAtMs < B.second.SavedAtMs; });
            Entries.erase(Oldest);
        }
        File = Path;
        Snapshot = Entries;
    }
    if (File.empty()) {
        return true;
    }
    if (Result<void> Written = Write(File, Snapshot); !Written) {
        YTM_LOG(LogCache, Warning, "Page cache not saved: {}", Written.error().ToString());
    }
    return true;
}

Result<void> PageCache::Write(const std::filesystem::path& File, const std::map<std::string, CachedShelfPage>& Snapshot) {
    // Newest first, so the byte bound drops the oldest pages.
    std::vector<std::pair<std::string, const CachedShelfPage*>> Ordered;
    for (const auto& [Key, Page] : Snapshot) {
        Ordered.emplace_back(Key, &Page);
    }
    std::ranges::sort(Ordered, [](const auto& A, const auto& B) { return A.second->SavedAtMs > B.second->SavedAtMs; });
    nlohmann::json Entries = nlohmann::json::array();
    std::size_t Bytes = 64;
    for (const auto& [Key, Page] : Ordered) {
        nlohmann::json Entry = EntryJson(Key, *Page);
        const std::size_t Size = SizeOf(Entry) + 1;
        if (Bytes + Size > MaxFileBytes) {
            continue;
        }
        Bytes += Size;
        Entries.push_back(std::move(Entry));
    }
    const std::string Text = nlohmann::json{{"version", FormatVersion}, {"entries", std::move(Entries)}}.dump();
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    return WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

void PageCache::Clear() {
    std::scoped_lock Writing(WriteMutex);
    std::filesystem::path File;
    {
        std::scoped_lock Lock(Mutex);
        Entries.clear();
        ++Epoch;
        bLoadPending = false; // a load still running belongs to the old epoch and is dropped
        File = Path;
    }
    LoadDone.notify_all();
    if (!File.empty()) {
        std::error_code Ec;
        std::filesystem::remove(File, Ec);
    }
}

} // namespace unsignedhx
