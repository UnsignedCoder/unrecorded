#include "engine/Public/Cache/DetailPageCache.h"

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
    /** Upper bounds on load: YTM's album and artist pages are far smaller; anything bigger is not ours. */
    constexpr std::size_t MaxTracksPerAlbum = 1000;
    constexpr std::size_t MaxShelvesPerPage = 40;
    constexpr std::size_t MaxItemsPerShelf = 400;

    bool ShelvesWithinBounds(const std::vector<Shelf>& Shelves) {
        return Shelves.size() <= MaxShelvesPerPage &&
               std::ranges::all_of(Shelves, [](const Shelf& S) { return S.Cards.size() <= MaxItemsPerShelf && S.Tracks.size() <= MaxItemsPerShelf; });
    }

    bool WithinBounds(const Album& Value) {
        return !Value.BrowseId.empty() && Value.BrowseId.size() <= DetailPageCache::MaxIdBytes && Value.Tracks.size() <= MaxTracksPerAlbum &&
               ShelvesWithinBounds(Value.MoreShelves);
    }

    bool WithinBounds(const Artist& Value) {
        return !Value.ChannelId.empty() && Value.ChannelId.size() <= DetailPageCache::MaxIdBytes && ShelvesWithinBounds(Value.Shelves);
    }

    template <typename T>
    nlohmann::json EntryJson(const T& Cached) {
        return {{"saved_at_ms", Cached.SavedAtMs}, {"value", ToJson(Cached.Value)}};
    }

    /** Reads one list of entries ("albums" or "artists"); the whole file is refused on any mismatch. */
    template <typename T, typename FromJsonFn, typename IdOf>
    Result<void> ReadList(const nlohmann::json& Root, const char* Name, const std::size_t MaxCount, FromJsonFn FromJson, IdOf Id,
                          std::map<std::string, T>& Out) {
        const auto List = Root.find(Name);
        if (List == Root.end()) {
            return {}; // an older writer that had none
        }
        if (!List->is_array() || List->size() > MaxCount) {
            return MakeError(ErrorCode::SchemaViolation, std::string("detail cache ") + Name + " malformed or too many");
        }
        for (const nlohmann::json& Entry : *List) {
            if (!Entry.is_object()) {
                return MakeError(ErrorCode::SchemaViolation, "detail cache entry is not an object");
            }
            const auto Saved = Entry.find("saved_at_ms");
            const auto Value = Entry.find("value");
            if (Saved == Entry.end() || !Saved->is_number_integer() || Saved->get<std::int64_t>() < 0 || Value == Entry.end() || !Value->is_object()) {
                return MakeError(ErrorCode::SchemaViolation, "detail cache entry is malformed");
            }
            T Cached{FromJson(*Value), Saved->get<std::int64_t>()};
            if (!WithinBounds(Cached.Value)) {
                return MakeError(ErrorCode::SchemaViolation, "detail cache entry is out of bounds");
            }
            std::string Key = Id(Cached.Value);
            Out[std::move(Key)] = std::move(Cached);
        }
        return {};
    }

    /** Drops the least recently fetched entries beyond Max. */
    template <typename T>
    void Trim(std::map<std::string, T>& Entries, const std::size_t Max) {
        while (Entries.size() > Max) {
            Entries.erase(std::min_element(Entries.begin(), Entries.end(), [](const auto& A, const auto& B) { return A.second.SavedAtMs < B.second.SavedAtMs; }));
        }
    }
} // namespace

Result<DetailPageCache::Contents> DetailPageCache::Parse(const std::string_view Text) {
    if (Text.size() > MaxFileBytes) {
        return MakeError(ErrorCode::InvalidArgument, "detail cache file is too large");
    }
    // An artist nests about 8 levels deep (artist > shelves > shelf > cards > card > artists > artist).
    Result<nlohmann::json> Json = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxFileBytes});
    if (!Json) {
        return std::unexpected(Json.error());
    }
    if (!Json->is_object()) {
        return MakeError(ErrorCode::SchemaViolation, "detail cache is not an object");
    }
    const auto Version = Json->find("version");
    if (Version == Json->end() || !Version->is_number_integer() || Version->get<std::int64_t>() != FormatVersion) {
        return MakeError(ErrorCode::SchemaViolation, "detail cache has another version");
    }
    Contents Out;
    if (Result<void> Read = ReadList<CachedAlbum>(*Json, "albums", MaxAlbums, &AlbumFromJson, [](const Album& A) { return A.BrowseId; }, Out.Albums); !Read) {
        return std::unexpected(Read.error());
    }
    if (Result<void> Read = ReadList<CachedArtist>(*Json, "artists", MaxArtists, &ArtistFromJson, [](const Artist& A) { return A.ChannelId; }, Out.Artists);
        !Read) {
        return std::unexpected(Read.error());
    }
    return Out;
}

std::uint64_t DetailPageCache::BeginRebind(std::filesystem::path File) {
    std::scoped_lock Lock(Mutex);
    Path = std::move(File);
    Entries = {};
    bLoadPending = !Path.empty();
    return ++Epoch;
}

std::size_t DetailPageCache::FinishLoad(const std::uint64_t ForEpoch) {
    std::filesystem::path File;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch != ForEpoch) {
            return 0;
        }
        File = Path;
    }
    Contents Loaded;
    std::error_code Ec;
    const std::uintmax_t Size = File.empty() ? 0 : std::filesystem::file_size(File, Ec);
    if (File.empty() || Ec) {
        // Nothing cached for this identity yet.
    } else if (Size > MaxFileBytes) {
        YTM_LOG(LogCache, Warning, "Detail page cache ignored: {} bytes is over the {} byte bound", Size, MaxFileBytes);
    } else {
        std::ifstream In(File, std::ios::binary);
        const std::string Text((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        if (Result<Contents> Parsed = Parse(Text); Parsed) {
            Loaded = std::move(*Parsed);
        } else {
            YTM_LOG(LogCache, Warning, "Detail page cache ignored: {}", Parsed.error().ToString());
        }
    }
    std::size_t Count = 0;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch == ForEpoch) {
            Entries = std::move(Loaded);
            Count = Entries.Albums.size() + Entries.Artists.size();
            bLoadPending = false;
            if (Count > 0) {
                YTM_LOG(LogCache, Info, "Detail page cache: {} albums, {} artists from disk", Entries.Albums.size(), Entries.Artists.size());
            }
        }
    }
    LoadDone.notify_all();
    return Count;
}

std::size_t DetailPageCache::Rebind(std::filesystem::path File) {
    return FinishLoad(BeginRebind(std::move(File)));
}

bool DetailPageCache::WaitLoaded(std::unique_lock<std::mutex>& Lock) const {
    return !bLoadPending || LoadDone.wait_for(Lock, std::chrono::seconds{2}, [this] { return !bLoadPending; });
}

std::optional<CachedAlbum> DetailPageCache::GetAlbum(const std::string& BrowseId) const {
    std::unique_lock Lock(Mutex);
    if (!WaitLoaded(Lock)) {
        return std::nullopt;
    }
    const auto It = Entries.Albums.find(BrowseId);
    return It == Entries.Albums.end() ? std::nullopt : std::optional<CachedAlbum>(It->second);
}

std::optional<CachedArtist> DetailPageCache::GetArtist(const std::string& ChannelId) const {
    std::unique_lock Lock(Mutex);
    if (!WaitLoaded(Lock)) {
        return std::nullopt;
    }
    const auto It = Entries.Artists.find(ChannelId);
    return It == Entries.Artists.end() ? std::nullopt : std::optional<CachedArtist>(It->second);
}

std::uint64_t DetailPageCache::GetEpoch() const {
    std::scoped_lock Lock(Mutex);
    return Epoch;
}

std::size_t DetailPageCache::AlbumCount() const {
    std::scoped_lock Lock(Mutex);
    return Entries.Albums.size();
}

std::size_t DetailPageCache::ArtistCount() const {
    std::scoped_lock Lock(Mutex);
    return Entries.Artists.size();
}

template <typename F>
bool DetailPageCache::Update(const std::uint64_t ExpectedEpoch, F&& Change) {
    std::scoped_lock Writing(WriteMutex);
    std::filesystem::path File;
    Contents Snapshot;
    {
        std::scoped_lock Lock(Mutex);
        if (Epoch != ExpectedEpoch || !Change(Entries)) {
            return false; // the account changed while the page was loading, or nothing to change
        }
        Trim(Entries.Albums, MaxAlbums);
        Trim(Entries.Artists, MaxArtists);
        File = Path;
        Snapshot = Entries;
    }
    if (!File.empty()) {
        if (Result<void> Written = Write(File, Snapshot); !Written) {
            YTM_LOG(LogCache, Warning, "Detail page cache not saved: {}", Written.error().ToString());
        }
    }
    return true;
}

bool DetailPageCache::PutAlbum(const Album& Value, const std::int64_t NowMs, const std::uint64_t ExpectedEpoch) {
    if (!WithinBounds(Value)) {
        return false;
    }
    CachedAlbum Cached{Value, NowMs};
    if (EntryJson(Cached).dump().size() > MaxEntryBytes) {
        YTM_LOG(LogCache, Debug, "Album '{}' not cached: over {} bytes", Value.BrowseId, MaxEntryBytes);
        return false;
    }
    return Update(ExpectedEpoch, [&](Contents& Into) {
        Into.Albums[Value.BrowseId] = std::move(Cached);
        return true;
    });
}

bool DetailPageCache::PutArtist(const Artist& Value, const std::int64_t NowMs, const std::uint64_t ExpectedEpoch) {
    if (!WithinBounds(Value)) {
        return false;
    }
    CachedArtist Cached{Value, NowMs};
    if (EntryJson(Cached).dump().size() > MaxEntryBytes) {
        YTM_LOG(LogCache, Debug, "Artist '{}' not cached: over {} bytes", Value.ChannelId, MaxEntryBytes);
        return false;
    }
    return Update(ExpectedEpoch, [&](Contents& Into) {
        Into.Artists[Value.ChannelId] = std::move(Cached);
        return true;
    });
}

void DetailPageCache::PatchArtistSubscribed(const std::string& ChannelId, const bool bSubscribed) {
    (void)Update(GetEpoch(), [&](Contents& Into) {
        const auto It = Into.Artists.find(ChannelId);
        if (It == Into.Artists.end() || It->second.Value.bSubscribed == bSubscribed) {
            return false;
        }
        It->second.Value.bSubscribed = bSubscribed;
        return true;
    });
}

Result<void> DetailPageCache::Write(const std::filesystem::path& File, const Contents& Snapshot) {
    // Newest first within each kind, albums before artists, so the byte bound drops the oldest.
    std::size_t Bytes = 64;
    const auto Ordered = [&Bytes](const auto& Map) {
        std::vector<const typename std::decay_t<decltype(Map)>::mapped_type*> Items;
        for (const auto& [Key, Cached] : Map) {
            Items.push_back(&Cached);
        }
        std::ranges::sort(Items, [](const auto* A, const auto* B) { return A->SavedAtMs > B->SavedAtMs; });
        nlohmann::json List = nlohmann::json::array();
        for (const auto* Cached : Items) {
            nlohmann::json Entry = EntryJson(*Cached);
            const std::size_t Size = Entry.dump().size() + 1;
            if (Bytes + Size > MaxFileBytes) {
                continue;
            }
            Bytes += Size;
            List.push_back(std::move(Entry));
        }
        return List;
    };
    nlohmann::json Albums = Ordered(Snapshot.Albums);
    nlohmann::json Artists = Ordered(Snapshot.Artists);
    const std::string Text = nlohmann::json{{"version", FormatVersion}, {"albums", std::move(Albums)}, {"artists", std::move(Artists)}}.dump();
    std::error_code Ec;
    std::filesystem::create_directories(File.parent_path(), Ec);
    return WriteFileAtomic(File, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

void DetailPageCache::Clear() {
    std::scoped_lock Writing(WriteMutex);
    std::filesystem::path File;
    {
        std::scoped_lock Lock(Mutex);
        Entries = {};
        ++Epoch;
        bLoadPending = false;
        File = Path;
    }
    LoadDone.notify_all();
    if (!File.empty()) {
        std::error_code Ec;
        std::filesystem::remove(File, Ec);
    }
}

} // namespace unsignedhx
