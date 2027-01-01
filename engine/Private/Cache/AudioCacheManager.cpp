#include "engine/Public/Cache/AudioCacheManager.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <optional>
#include <set>

#include <nlohmann/json.hpp>

#include "engine/Public/Cache/EncryptedFile.h"
#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"
#include "engine/Public/Crypto/SecretProtector.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/SecureMemory.h"

namespace unsignedhx {

namespace {
    constexpr char KeyEntropy[] = "unsignedhx.ytm-desktop.cache-key.v1";
    /** HMAC label that derives the file-name key from the cache key (domain separation). */
    constexpr std::string_view NameKeyLabel = "ytm-desktop.cache.name.v1";
    /** AAD of the v2 inventory; v1 inventories were sealed with an empty AAD. */
    constexpr std::string_view InventoryAad = "ytm-desktop.inventory.v2";
    constexpr int InventoryFormat = 2;
    constexpr const char* InventoryName = "inventory.bin";

    std::span<const std::uint8_t> AsBytes(const std::string_view Text) { return {reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()}; }

    std::int64_t NowUnix() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    /**
     * The whole file, or IoError when it can't be opened or read. Returning an empty buffer for
     * that made LoadOrCreateKey see "unusable key" and replace it, discarding the whole cache,
     * when the file was only locked for a moment (an antivirus scan, a backup tool: ADR-0238).
     */
    Result<std::vector<std::uint8_t>> ReadAll(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        if (!File) {
            return MakeError(ErrorCode::IoError, "cannot open the file");
        }
        std::vector<std::uint8_t> Bytes{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        if (File.bad()) {
            return MakeError(ErrorCode::IoError, "cannot read the file");
        }
        return Bytes;
    }

    /**
     * Loads the protected cache key (DPAPI, plus the TPM when available: ADR-0140), or creates one.
     * OutCreated = true when a fresh key was made. A DPAPI-only key from an older build is
     * re-protected with the TPM (same key bytes, so every cached file stays readable). A transient
     * TPM failure is an error, never a reason to make a new key (that would discard every download).
     */
    Result<std::vector<std::uint8_t>> LoadOrCreateKey(const std::filesystem::path& KeyFile, bool& OutCreated) {
        const SecretProtector Protector(std::string_view(KeyEntropy, sizeof(KeyEntropy) - 1));
        OutCreated = false;
        std::error_code Ec;
        if (std::filesystem::exists(KeyFile, Ec)) {
            Result<std::vector<std::uint8_t>> Blob = ReadAll(KeyFile);
            if (!Blob) {
                // Never a reason to make a new key: the old one is still there, just not readable now.
                return MakeError(ErrorCode::IoError, "the cache key file couldn't be read; the audio cache is unavailable this run: " + Blob.error().Message);
            }
            Result<SecretProtector::Unprotected> Opened = Protector.Unprotect(*Blob);
            if (!Opened && Opened.error().Code == ErrorCode::DeviceError) {
                return MakeError(ErrorCode::DeviceError, "the TPM didn't answer; the audio cache is unavailable this run: " + Opened.error().Message);
            }
            if (Opened && Opened->Plain.size() == AesGcm::KeyBytes) {
                if (Opened->Format == SecretFormat::DpapiOnly && Protector.WillUseTpm()) {
                    Result<std::vector<std::uint8_t>> Rewrapped = Protector.Protect(Opened->Plain, "ytm-desktop cache key");
                    if (Rewrapped && SecretProtector::DetectFormat(*Rewrapped) == SecretFormat::TpmWrapped && WriteFileAtomic(KeyFile, *Rewrapped)) {
                        YTM_LOG(LogCache, Info, "Cache key migrated to TPM-wrapped protection");
                    } else {
                        YTM_LOG(LogCache, Warning, "Couldn't migrate the cache key to TPM protection; keeping the DPAPI-only key");
                    }
                }
                return std::move(Opened->Plain);
            }
            if (Opened) {
                SecureMemory::Zero(Opened->Plain.data(), Opened->Plain.size());
            }
            YTM_LOG(LogCache, Warning, "Cache key unusable (different user/machine, or the TPM was cleared?); creating a new key and discarding the old cache");
        }
        Result<std::vector<std::uint8_t>> Key = AesGcm::RandomBytes(AesGcm::KeyBytes);
        if (!Key) {
            return std::unexpected(Key.error());
        }
        Result<std::vector<std::uint8_t>> Blob = Protector.Protect(*Key, "ytm-desktop cache key");
        if (!Blob) {
            SecureMemory::Zero(Key->data(), Key->size());
            return MakeError(ErrorCode::CryptoError, "could not protect the cache key");
        }
        std::filesystem::create_directories(KeyFile.parent_path(), Ec);
        // Atomic + flushed: a crash mid-write must never leave a torn key (that would wipe the cache).
        const Result<void> Written = WriteFileAtomic(KeyFile, *Blob);
        if (!Written) {
            SecureMemory::Zero(Key->data(), Key->size());
            return std::unexpected(Written.error());
        }
        OutCreated = true;
        return Key;
    }

    /** A loudness worth keeping: finite and within +-100 dB, as ParsePlayerResponse accepts it (ADR-0235). */
    std::optional<double> CleanLoudness(const std::optional<double> Db) {
        if (!Db || !std::isfinite(*Db) || std::abs(*Db) > 100.0) {
            return std::nullopt;
        }
        return Db;
    }

    /** Text limits for the stored titles: YouTube's own are far shorter. */
    constexpr std::size_t MaxTextBytes = 512;
    constexpr std::size_t MaxUrlBytes = 2048;
    /** More than any playlist (5,000 tracks) several times over. */
    constexpr std::size_t MaxQueuedDownloads = 50'000;

    /** Text cut to Max bytes, never inside a UTF-8 character. */
    std::string Clip(const std::string& Text, const std::size_t Max) {
        if (Text.size() <= Max) {
            return Text;
        }
        std::size_t End = Max;
        while (End > 0 && (static_cast<unsigned char>(Text[End]) & 0xC0) == 0x80) {
            --End;
        }
        return Text.substr(0, End);
    }

    /** A string member, clipped; empty when missing or of another type. */
    std::string TextOf(const nlohmann::json& Row, const char* Key, const std::size_t Max) {
        const auto It = Row.find(Key);
        return It != Row.end() && It->is_string() ? Clip(It->get_ref<const std::string&>(), Max) : std::string();
    }

    /** Adds title, artists and cover to a row (only what there is, so plain cache rows don't grow). */
    void PutTexts(nlohmann::json& Row, const std::string& Title, const std::string& Artists, const std::string& Thumbnail) {
        if (!Title.empty()) {
            Row["n"] = Clip(Title, MaxTextBytes);
        }
        if (!Artists.empty()) {
            Row["a"] = Clip(Artists, MaxTextBytes);
        }
        if (!Thumbnail.empty() && Thumbnail.size() <= MaxUrlBytes) {
            Row["h"] = Thumbnail;
        }
    }

    /** Type-checked inventory row (an authenticated file, but never trust shapes). nullopt = skip. */
    std::optional<CacheEntry> EntryFromJson(const nlohmann::json& Row) {
        if (!Row.is_object()) {
            return std::nullopt;
        }
        const auto V = Row.find("v");
        if (V == Row.end() || !V->is_string() || V->get_ref<const std::string&>().empty() ||
            V->get_ref<const std::string&>().size() > EncryptedFile::MaxBoundIdBytes) {
            return std::nullopt;
        }
        CacheEntry Entry;
        Entry.VideoId = V->get<std::string>();
        if (const auto B = Row.find("b"); B != Row.end() && B->is_number_unsigned()) {
            Entry.Bytes = B->get<std::uint64_t>();
        }
        if (const auto T = Row.find("t"); T != Row.end() && T->is_number_integer()) {
            Entry.LastPlayedUnix = T->get<std::int64_t>();
        }
        if (const auto P = Row.find("p"); P != Row.end() && P->is_boolean()) {
            Entry.bPinned = P->get<bool>();
        }
        if (const auto I = Row.find("i"); I != Row.end() && I->is_number_integer()) {
            Entry.Itag = static_cast<int>(std::clamp<std::int64_t>(I->get<std::int64_t>(), 0, 100'000));
        }
        if (const auto L = Row.find("l"); L != Row.end() && L->is_number()) {
            Entry.LoudnessDb = CleanLoudness(L->get<double>());
        }
        Entry.Title = TextOf(Row, "n", MaxTextBytes);
        Entry.Artists = TextOf(Row, "a", MaxTextBytes);
        Entry.Thumbnail = TextOf(Row, "h", MaxUrlBytes);
        return Entry;
    }

    /** Type-checked download queue row. nullopt = skip. */
    std::optional<QueuedDownload> QueuedFromJson(const nlohmann::json& Row) {
        if (!Row.is_object()) {
            return std::nullopt;
        }
        QueuedDownload Item;
        const auto V = Row.find("v");
        if (V == Row.end() || !V->is_string() || V->get_ref<const std::string&>().empty() ||
            V->get_ref<const std::string&>().size() > EncryptedFile::MaxBoundIdBytes) {
            return std::nullopt;
        }
        Item.Track.VideoId = V->get<std::string>();
        Item.Track.Title = TextOf(Row, "n", MaxTextBytes);
        Item.Track.Artists = TextOf(Row, "a", MaxTextBytes);
        Item.Track.Thumbnail = TextOf(Row, "h", MaxUrlBytes);
        const auto F = Row.find("f");
        Item.bFailed = F != Row.end() && F->is_boolean() && F->get<bool>();
        Item.Error = TextOf(Row, "e", MaxTextBytes);
        return Item;
    }

    bool IsValidVideoId(const std::string& VideoId) { return !VideoId.empty() && VideoId.size() <= EncryptedFile::MaxBoundIdBytes; }
} // namespace

AudioCacheManager::~AudioCacheManager() { SecureMemory::Zero(NameKey.data(), NameKey.size()); }

Result<std::unique_ptr<AudioCacheManager>> AudioCacheManager::Create(const std::filesystem::path& Directory, const std::filesystem::path& KeyFile,
                                                                     const std::uint64_t MaxBytes) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "cannot create cache directory");
    }
    // The sweeps below delete by name: a junctioned cache folder would point them elsewhere (M0-10).
    if (Result<void> Links = SafeFs::RefuseLinks(Directory); !Links) {
        return std::unexpected(Links.error());
    }
    bool bNewKey = false;
    Result<std::vector<std::uint8_t>> Key = LoadOrCreateKey(KeyFile, bNewKey);
    if (!Key) {
        return std::unexpected(Key.error());
    }
    Result<AesGcm> Cipher = AesGcm::Create(*Key);
    Result<std::array<std::uint8_t, 32>> NameKey = Hash::HmacSha256(*Key, AsBytes(NameKeyLabel));
    SecureMemory::Zero(Key->data(), Key->size());
    if (!Cipher) {
        return std::unexpected(Cipher.error());
    }
    if (!NameKey) {
        return std::unexpected(NameKey.error());
    }

    std::unique_ptr<AudioCacheManager> Manager(new AudioCacheManager());
    Manager->Directory = Directory;
    Manager->Cipher = std::make_shared<const AesGcm>(std::move(*Cipher));
    Manager->NameKey = *NameKey;
    SecureMemory::Zero(NameKey->data(), NameKey->size());
    Manager->MaxBytes = MaxBytes;
    std::scoped_lock Lock(Manager->Mutex);
    if (bNewKey) {
        // Files sealed with a previous key can never be read again: remove them.
        // Collect first, then delete: removing entries mid-walk is unspecified for the iterator.
        std::vector<std::filesystem::path> Stale;
        FsNoThrow::ForEachEntry(Directory, [&](const std::filesystem::directory_entry& Item) {
            if (Item.path().extension() == ".ytmc" || Item.path().extension() == ".part" || Item.path().filename() == InventoryName) {
                Stale.push_back(Item.path());
            }
        });
        for (const std::filesystem::path& Path : Stale) {
            std::filesystem::remove(Path, Ec);
        }
    } else {
        Manager->LoadInventory();
    }
    Manager->SweepOrphans();
    Manager->SweepPartials();
    Manager->EvictLocked();
    if (Result<void> Saved = Manager->SaveInventory(); !Saved) {
        YTM_LOG(LogCache, Warning, "Cache inventory not saved at startup: {}", Saved.error().ToString());
    }
    return Manager;
}

Result<std::filesystem::path> AudioCacheManager::FileFor(const std::string& VideoId) const {
    Result<std::array<std::uint8_t, 32>> Mac = Hash::HmacSha256(NameKey, AsBytes(VideoId));
    if (!Mac) {
        return std::unexpected(Mac.error());
    }
    return Directory / (Hash::ToHex(*Mac) + ".ytmc");
}

Result<std::filesystem::path> AudioCacheManager::GetFilePath(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    return FileFor(VideoId);
}

Result<std::filesystem::path> AudioCacheManager::PartialFor(const std::string& VideoId) const {
    Result<std::filesystem::path> Path = FileFor(VideoId);
    if (Path) {
        Path->replace_extension(".part");
    }
    return Path;
}

void AudioCacheManager::LoadInventory() {
    const Result<std::vector<std::uint8_t>> Read = ReadAll(Directory / InventoryName);
    const std::vector<std::uint8_t> Blob = Read ? *Read : std::vector<std::uint8_t>();
    if (Blob.size() <= AesGcm::NonceBytes) {
        return; // missing (first run) or unreadable: start empty, as before
    }
    const std::span<const std::uint8_t> Nonce(Blob.data(), AesGcm::NonceBytes);
    const std::span<const std::uint8_t> Sealed = std::span(Blob).subspan(AesGcm::NonceBytes);
    bool bLegacy = false;
    Result<std::vector<std::uint8_t>> Plain = Cipher->Open(Nonce, AsBytes(InventoryAad), Sealed);
    if (!Plain) {
        Plain = Cipher->Open(Nonce, std::span<const std::uint8_t>(), Sealed);
        bLegacy = static_cast<bool>(Plain);
    }
    if (!Plain) {
        YTM_LOG(LogCache, Warning, "Cache inventory failed authentication; rebuilding from scratch");
        return;
    }
    Result<nlohmann::json> Json = ParseJson(std::string_view(reinterpret_cast<const char*>(Plain->data()), Plain->size()));
    SecureMemory::Zero(Plain->data(), Plain->size());
    if (!Json) {
        return;
    }
    const nlohmann::json* Rows = nullptr;
    if (bLegacy && Json->is_array()) {
        Rows = &*Json;
    } else if (!bLegacy && Json->is_object()) {
        const auto Format = Json->find("format");
        const auto Items = Json->find("entries");
        if (Format != Json->end() && Format->is_number_integer() && Format->get<std::int64_t>() == InventoryFormat && Items != Json->end() &&
            Items->is_array()) {
            Rows = &*Items;
        }
        // Additive (ADR-0354): an older build ignores it, and a file without it has no queue.
        if (const auto Waiting = Json->find("queue"); Rows && Waiting != Json->end() && Waiting->is_array()) {
            for (const nlohmann::json& Row : *Waiting) {
                if (std::optional<QueuedDownload> Item = QueuedFromJson(Row); Item && DownloadQueue.size() < MaxQueuedDownloads) {
                    DownloadQueue.push_back(std::move(*Item));
                }
            }
        }
    }
    if (!Rows) {
        YTM_LOG(LogCache, Warning, "Cache inventory has an unexpected shape; rebuilding from scratch");
        return;
    }

    std::size_t Migrated = 0;
    std::size_t Dropped = 0;
    for (const nlohmann::json& Row : *Rows) {
        std::optional<CacheEntry> Entry = EntryFromJson(Row);
        if (!Entry) {
            continue;
        }
        std::error_code Ec;
        if (bLegacy) {
            // v1 names were SHA256(videoId): re-seal pinned downloads; plain cache is dropped
            // (the sweep deletes the old file), it is re-fetched on the next play.
            const std::filesystem::path LegacyPath = Directory / (Hash::ToHex(Hash::Sha256(Entry->VideoId)) + ".ytmc");
            if (!Entry->bPinned || !std::filesystem::exists(LegacyPath, Ec)) {
                ++Dropped;
                continue;
            }
            if (Result<void> Done = MigrateLegacyFile(Entry->VideoId, LegacyPath); !Done) {
                YTM_LOG(LogCache, Warning, "Pinned track could not be migrated to the v2 cache format: {}", Done.error().ToString());
                ++Dropped;
                continue;
            }
            ++Migrated;
            Entries.emplace(Entry->VideoId, std::move(*Entry));
            continue;
        }
        const Result<std::filesystem::path> Path = FileFor(Entry->VideoId);
        if (Path && std::filesystem::exists(*Path, Ec)) {
            Entries.emplace(Entry->VideoId, std::move(*Entry));
        }
    }
    if (bLegacy) {
        YTM_LOG(LogCache, Info, "Cache migrated to v2 names: {} pinned tracks re-sealed, {} cached tracks dropped", Migrated, Dropped);
    }
}

Result<void> AudioCacheManager::MigrateLegacyFile(const std::string& VideoId, const std::filesystem::path& LegacyPath) {
    Result<std::shared_ptr<EncryptedByteSource>> Source = EncryptedByteSource::Open(LegacyPath, Cipher, VideoId, true);
    if (!Source) {
        return std::unexpected(Source.error());
    }
    const std::optional<std::uint64_t> Size = (*Source)->Size();
    if (!Size || *Size > 2ull * 1024 * 1024 * 1024) {
        return MakeError(ErrorCode::InvalidArgument, "legacy cache file implausibly large");
    }
    // Plaintext stays in memory only and is wiped after re-sealing.
    std::vector<std::uint8_t> Plain(static_cast<std::size_t>(*Size));
    Result<std::size_t> Read = (*Source)->ReadAt(0, std::as_writable_bytes(std::span(Plain)));
    Source->reset();
    if (!Read || *Read != Plain.size()) {
        SecureMemory::Zero(Plain.data(), Plain.size());
        return Read ? MakeError(ErrorCode::IoError, "legacy cache file short read") : Result<void>(std::unexpected(Read.error()));
    }
    const Result<std::filesystem::path> Target = FileFor(VideoId);
    Result<void> Written = Target ? EncryptedFile::Write(*Target, *Cipher, VideoId, Plain) : Result<void>(std::unexpected(Target.error()));
    SecureMemory::Zero(Plain.data(), Plain.size());
    if (!Written) {
        return Written;
    }
    std::error_code Ec;
    std::filesystem::remove(LegacyPath, Ec);
    return {};
}

void AudioCacheManager::SweepOrphans() {
    std::set<std::filesystem::path> Keep;
    for (const auto& [Id, E] : Entries) {
        if (const Result<std::filesystem::path> Path = FileFor(Id); Path) {
            Keep.insert(Path->filename());
        }
    }
    std::error_code Ec;
    std::vector<std::filesystem::path> Orphans;
    FsNoThrow::ForEachEntry(Directory, [&](const std::filesystem::directory_entry& Item) {
        const std::filesystem::path& Path = Item.path();
        const bool bTemp = Path.extension() == ".tmp";
        const bool bUnreferenced = Path.extension() == ".ytmc" && !Keep.contains(Path.filename());
        if (bTemp || bUnreferenced) {
            Orphans.push_back(Path);
        }
    });
    for (const std::filesystem::path& Path : Orphans) {
        std::filesystem::remove(Path, Ec);
    }
    if (!Orphans.empty()) {
        YTM_LOG(LogCache, Info, "Removed {} orphaned cache files (crash leftovers or unreferenced)", Orphans.size());
    }
}

void AudioCacheManager::SweepPartials() {
    std::set<std::filesystem::path> Keep;
    for (const QueuedDownload& Item : DownloadQueue) {
        if (const Result<std::filesystem::path> Path = PartialFor(Item.Track.VideoId); Path) {
            Keep.insert(Path->filename());
        }
    }
    std::vector<std::filesystem::path> Stale;
    FsNoThrow::ForEachEntry(Directory, [&](const std::filesystem::directory_entry& Item) {
        if (Item.path().extension() == ".part" && !Keep.contains(Item.path().filename())) {
            Stale.push_back(Item.path());
        }
    });
    std::error_code Ec;
    for (const std::filesystem::path& Path : Stale) {
        std::filesystem::remove(Path, Ec);
    }
}

Result<void> AudioCacheManager::SaveInventory() const {
    nlohmann::json Rows = nlohmann::json::array();
    for (const auto& [Id, E] : Entries) {
        nlohmann::json Row = {{"v", E.VideoId}, {"b", E.Bytes}, {"t", E.LastPlayedUnix}, {"p", E.bPinned}, {"i", E.Itag}};
        if (E.LoudnessDb) {
            Row["l"] = *E.LoudnessDb;
        }
        PutTexts(Row, E.Title, E.Artists, E.Thumbnail);
        Rows.push_back(std::move(Row));
    }
    nlohmann::json Document = {{"format", InventoryFormat}, {"entries", std::move(Rows)}};
    if (!DownloadQueue.empty()) {
        nlohmann::json Waiting = nlohmann::json::array();
        for (const QueuedDownload& Item : DownloadQueue) {
            nlohmann::json Row = {{"v", Item.Track.VideoId}};
            PutTexts(Row, Item.Track.Title, Item.Track.Artists, Item.Track.Thumbnail);
            if (Item.bFailed) {
                Row["f"] = true;
                Row["e"] = Clip(Item.Error, MaxTextBytes);
            }
            Waiting.push_back(std::move(Row));
        }
        Document["queue"] = std::move(Waiting);
    }
    // Titles are untrusted bytes: a broken UTF-8 sequence is replaced, never an exception.
    const std::string Text = Document.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    const Result<std::vector<std::uint8_t>> Nonce = AesGcm::RandomBytes(AesGcm::NonceBytes);
    if (!Nonce) {
        return std::unexpected(Nonce.error());
    }
    Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(*Nonce, AsBytes(InventoryAad), AsBytes(Text));
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    std::vector<std::uint8_t> Blob(*Nonce);
    Blob.insert(Blob.end(), Sealed->begin(), Sealed->end());
    return WriteFileAtomic(Directory / InventoryName, Blob);
}

bool AudioCacheManager::IsCached(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    return Entries.contains(VideoId);
}

bool AudioCacheManager::IsPinned(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(VideoId);
    return It != Entries.end() && It->second.bPinned;
}

Result<std::shared_ptr<IByteSource>> AudioCacheManager::Open(const std::string& VideoId) {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(VideoId);
    if (It == Entries.end()) {
        return MakeError(ErrorCode::NotFound, "not cached");
    }
    const Result<std::filesystem::path> Path = FileFor(VideoId);
    if (!Path) {
        return std::unexpected(Path.error());
    }
    Result<std::shared_ptr<EncryptedByteSource>> Source = EncryptedByteSource::Open(*Path, Cipher, VideoId);
    if (!Source) {
        // Corrupt or tampered: drop it so it's re-downloaded instead of failing forever.
        YTM_LOG(LogCache, Warning, "Cached file failed validation ({}); removing", Source.error().ToString());
        std::error_code Ec;
        std::filesystem::remove(*Path, Ec);
        Entries.erase(It);
        (void)SaveInventory();
        return std::unexpected(Source.error());
    }
    It->second.LastPlayedUnix = NowUnix();
    (void)SaveInventory();
    return std::shared_ptr<IByteSource>(std::move(*Source));
}

Result<void> AudioCacheManager::Store(const std::string& VideoId, const std::span<const std::uint8_t> Plaintext, const int Itag,
                                      const std::optional<double> LoudnessDb) {
    if (!IsValidVideoId(VideoId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    std::scoped_lock Lock(Mutex);
    const Result<std::filesystem::path> Path = FileFor(VideoId);
    if (!Path) {
        return std::unexpected(Path.error());
    }
    if (Result<void> Written = EncryptedFile::Write(*Path, *Cipher, VideoId, Plaintext); !Written) {
        return Written;
    }
    CacheEntry& Entry = Entries[VideoId];
    Entry.VideoId = VideoId; // the pin and the download's texts stay
    Entry.Bytes = Plaintext.size();
    Entry.LastPlayedUnix = NowUnix();
    Entry.Itag = Itag;
    Entry.LoudnessDb = CleanLoudness(LoudnessDb);
    EvictLocked();
    return SaveInventory();
}

Result<void> AudioCacheManager::SetPinned(const std::string& VideoId, const bool bPinned) {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(VideoId);
    if (It == Entries.end()) {
        return MakeError(ErrorCode::NotFound, "not cached");
    }
    It->second.bPinned = bPinned;
    if (!bPinned) {
        // No longer a download: the title goes, the file is plain cache.
        It->second.Title.clear();
        It->second.Artists.clear();
        It->second.Thumbnail.clear();
        EvictLocked(); // a released download now counts toward the limit
    }
    return SaveInventory();
}

Result<void> AudioCacheManager::PinDownload(const DownloadTrack& Track) {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(Track.VideoId);
    if (It == Entries.end()) {
        return MakeError(ErrorCode::NotFound, "not cached");
    }
    It->second.bPinned = true;
    It->second.Title = Clip(Track.Title, MaxTextBytes);
    It->second.Artists = Clip(Track.Artists, MaxTextBytes);
    It->second.Thumbnail = Track.Thumbnail.size() <= MaxUrlBytes ? Track.Thumbnail : std::string();
    RemovePartialLocked(Track.VideoId);
    std::erase_if(DownloadQueue, [&Track](const QueuedDownload& Item) { return Item.Track.VideoId == Track.VideoId; });
    return SaveInventory();
}

void AudioCacheManager::RemovePartialLocked(const std::string& VideoId) {
    if (const Result<std::filesystem::path> Partial = PartialFor(VideoId); Partial) {
        std::error_code Ec;
        std::filesystem::remove(*Partial, Ec);
    }
}

void AudioCacheManager::RemovePartial(const std::string& VideoId) {
    std::scoped_lock Lock(Mutex);
    RemovePartialLocked(VideoId);
}

Result<void> AudioCacheManager::RemoveDownloads() {
    std::scoped_lock Lock(Mutex);
    for (auto It = Entries.begin(); It != Entries.end();) {
        if (!It->second.bPinned) {
            ++It;
            continue;
        }
        if (const Result<std::filesystem::path> Path = FileFor(It->first); Path) {
            std::error_code Ec;
            std::filesystem::remove(*Path, Ec); // open in the player (Windows): the next start sweeps it
        }
        It = Entries.erase(It);
    }
    return SaveInventory();
}

Result<void> AudioCacheManager::SetDownloadQueue(std::vector<QueuedDownload> Queue) {
    std::scoped_lock Lock(Mutex);
    if (Queue.size() > MaxQueuedDownloads) {
        Queue.resize(MaxQueuedDownloads);
    }
    if (Queue == DownloadQueue) {
        return {};
    }
    DownloadQueue = std::move(Queue);
    SweepPartials();
    return SaveInventory();
}

std::vector<QueuedDownload> AudioCacheManager::GetDownloadQueue() const {
    std::scoped_lock Lock(Mutex);
    return DownloadQueue;
}

Result<std::unique_ptr<PartialDownload>> AudioCacheManager::OpenPartial(const std::string& VideoId, const DownloadSourceId& Source,
                                                                        std::vector<std::uint8_t>& OutBytes) {
    std::scoped_lock Lock(Mutex);
    const Result<std::filesystem::path> Path = PartialFor(VideoId);
    if (!Path) {
        return std::unexpected(Path.error());
    }
    return PartialDownload::Open(*Path, Cipher, VideoId, Source, OutBytes);
}

Result<void> AudioCacheManager::Remove(const std::string& VideoId) {
    std::scoped_lock Lock(Mutex);
    if (const Result<std::filesystem::path> Path = FileFor(VideoId); Path) {
        std::error_code Ec;
        std::filesystem::remove(*Path, Ec);
    }
    Entries.erase(VideoId);
    return SaveInventory();
}

Result<void> AudioCacheManager::Clear(const bool bIncludePinned) {
    std::scoped_lock Lock(Mutex);
    for (auto It = Entries.begin(); It != Entries.end();) {
        if (It->second.bPinned && !bIncludePinned) {
            ++It;
            continue;
        }
        if (const Result<std::filesystem::path> Path = FileFor(It->first); Path) {
            std::error_code Ec;
            std::filesystem::remove(*Path, Ec);
        }
        It = Entries.erase(It);
    }
    return SaveInventory();
}

void AudioCacheManager::SetMaxBytes(const std::uint64_t InMaxBytes) {
    std::scoped_lock Lock(Mutex);
    MaxBytes = InMaxBytes;
    EvictLocked();
    (void)SaveInventory();
}

void AudioCacheManager::EvictLocked() {
    // Only what eviction may remove counts: pinned downloads are the user's, kept whatever the
    // limit (ADR-0240). Counting them let a large offline library evict the whole cache.
    std::uint64_t Total = 0;
    for (const auto& [Id, E] : Entries) {
        if (!E.bPinned) {
            Total += E.Bytes;
        }
    }
    if (Total <= MaxBytes) {
        return;
    }
    std::vector<const CacheEntry*> Victims;
    for (const auto& [Id, E] : Entries) {
        if (!E.bPinned) {
            Victims.push_back(&E);
        }
    }
    std::ranges::sort(Victims, [](const CacheEntry* A, const CacheEntry* B) { return A->LastPlayedUnix < B->LastPlayedUnix; });
    std::vector<std::string> Remove;
    for (const CacheEntry* E : Victims) {
        if (Total <= MaxBytes) {
            break;
        }
        Total -= E->Bytes;
        Remove.push_back(E->VideoId);
    }
    for (const std::string& Id : Remove) {
        if (const Result<std::filesystem::path> Path = FileFor(Id); Path) {
            std::error_code Ec;
            std::filesystem::remove(*Path, Ec);
        }
        Entries.erase(Id);
    }
    if (!Remove.empty()) {
        YTM_LOG(LogCache, Info, "Evicted {} cached tracks to stay under the size limit", Remove.size());
    }
}

std::vector<CacheEntry> AudioCacheManager::GetInventory() const {
    std::scoped_lock Lock(Mutex);
    std::vector<CacheEntry> Out;
    for (const auto& [Id, E] : Entries) {
        Out.push_back(E);
    }
    return Out;
}

std::uint64_t AudioCacheManager::GetTotalBytes() const {
    std::scoped_lock Lock(Mutex);
    std::uint64_t Total = 0;
    for (const auto& [Id, E] : Entries) {
        Total += E.Bytes;
    }
    return Total;
}

std::uint64_t AudioCacheManager::GetPinnedBytes() const {
    std::scoped_lock Lock(Mutex);
    std::uint64_t Total = 0;
    for (const auto& [Id, E] : Entries) {
        if (E.bPinned) {
            Total += E.Bytes;
        }
    }
    return Total;
}

std::optional<double> AudioCacheManager::GetLoudnessDb(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(VideoId);
    return It == Entries.end() ? std::nullopt : It->second.LoudnessDb;
}

} // namespace unsignedhx
