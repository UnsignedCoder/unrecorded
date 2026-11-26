#include "engine/Public/Cache/AudioCacheManager.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <windows.h>
#include <dpapi.h>

#include <nlohmann/json.hpp>

#include "engine/Public/Cache/EncryptedFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

namespace {
    constexpr char KeyEntropy[] = "unsignedhx.ytm-desktop.cache-key.v1";

    std::int64_t NowUnix() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::vector<std::uint8_t> ReadAll(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    }

    /** Loads the DPAPI-protected cache key, or creates one. OutCreated = true when a fresh key was made. */
    Result<std::vector<std::uint8_t>> LoadOrCreateKey(const std::filesystem::path& KeyFile, bool& OutCreated) {
        DATA_BLOB Entropy{static_cast<DWORD>(sizeof(KeyEntropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(KeyEntropy))};
        OutCreated = false;
        std::error_code Ec;
        if (std::filesystem::exists(KeyFile, Ec)) {
            std::vector<std::uint8_t> Blob = ReadAll(KeyFile);
            DATA_BLOB In{static_cast<DWORD>(Blob.size()), Blob.data()};
            DATA_BLOB Out{};
            if (CryptUnprotectData(&In, nullptr, &Entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out) && Out.cbData == AesGcm::KeyBytes) {
                std::vector<std::uint8_t> Key(Out.pbData, Out.pbData + Out.cbData);
                SecureZeroMemory(Out.pbData, Out.cbData);
                LocalFree(Out.pbData);
                return Key;
            }
            YTM_LOG(LogCache, Warning, "Cache key unusable (different user/machine?); creating a new key and discarding the old cache");
        }
        std::vector<std::uint8_t> Key = AesGcm::RandomBytes(AesGcm::KeyBytes);
        DATA_BLOB In{static_cast<DWORD>(Key.size()), Key.data()};
        DATA_BLOB Out{};
        if (!CryptProtectData(&In, L"ytm-desktop cache key", &Entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out)) {
            return MakeError(ErrorCode::CryptoError, "could not protect the cache key");
        }
        std::filesystem::create_directories(KeyFile.parent_path(), Ec);
        {
            std::ofstream File(KeyFile, std::ios::binary | std::ios::trunc);
            File.write(reinterpret_cast<const char*>(Out.pbData), Out.cbData);
        }
        LocalFree(Out.pbData);
        OutCreated = true;
        return Key;
    }
} // namespace

Result<std::unique_ptr<AudioCacheManager>> AudioCacheManager::Create(const std::filesystem::path& Directory, const std::filesystem::path& KeyFile,
                                                                     const std::uint64_t MaxBytes) {
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "cannot create cache directory");
    }
    bool bNewKey = false;
    Result<std::vector<std::uint8_t>> Key = LoadOrCreateKey(KeyFile, bNewKey);
    if (!Key) {
        return std::unexpected(Key.error());
    }
    Result<AesGcm> Cipher = AesGcm::Create(*Key);
    SecureZeroMemory(Key->data(), Key->size());
    if (!Cipher) {
        return std::unexpected(Cipher.error());
    }

    std::unique_ptr<AudioCacheManager> Manager(new AudioCacheManager());
    Manager->Directory = Directory;
    Manager->Cipher = std::make_shared<const AesGcm>(std::move(*Cipher));
    Manager->MaxBytes = MaxBytes;
    std::scoped_lock Lock(Manager->Mutex);
    if (bNewKey) {
        // Files sealed with a previous key can never be read again: remove them.
        for (const auto& Item : std::filesystem::directory_iterator(Directory, Ec)) {
            if (Item.path().extension() == ".ytmc" || Item.path().filename() == "inventory.bin") {
                std::filesystem::remove(Item.path(), Ec);
            }
        }
    } else {
        Manager->LoadInventory();
    }
    return Manager;
}

std::filesystem::path AudioCacheManager::FileFor(const std::string& VideoId) const {
    return Directory / (Hash::ToHex(Hash::Sha256(VideoId)) + ".ytmc");
}

void AudioCacheManager::LoadInventory() {
    const std::filesystem::path Path = Directory / "inventory.bin";
    std::vector<std::uint8_t> Blob = ReadAll(Path);
    if (Blob.size() <= AesGcm::NonceBytes) {
        return;
    }
    const std::span<const std::uint8_t> Nonce(Blob.data(), AesGcm::NonceBytes);
    Result<std::vector<std::uint8_t>> Plain = Cipher->Open(Nonce, std::span<const std::uint8_t>(), std::span(Blob).subspan(AesGcm::NonceBytes));
    if (!Plain) {
        YTM_LOG(LogCache, Warning, "Cache inventory failed authentication; rebuilding from scratch");
        return;
    }
    Result<nlohmann::json> Json = ParseJson(std::string_view(reinterpret_cast<const char*>(Plain->data()), Plain->size()));
    if (!Json || !Json->is_array()) {
        return;
    }
    for (const auto& Row : *Json) {
        CacheEntry Entry{Row.value("v", ""), Row.value("b", std::uint64_t{0}), Row.value("t", std::int64_t{0}), Row.value("p", false), Row.value("i", 0)};
        std::error_code Ec;
        if (!Entry.VideoId.empty() && std::filesystem::exists(FileFor(Entry.VideoId), Ec)) {
            Entries.emplace(Entry.VideoId, std::move(Entry));
        }
    }
}

Result<void> AudioCacheManager::SaveInventory() const {
    nlohmann::json Rows = nlohmann::json::array();
    for (const auto& [Id, E] : Entries) {
        Rows.push_back({{"v", E.VideoId}, {"b", E.Bytes}, {"t", E.LastPlayedUnix}, {"p", E.bPinned}, {"i", E.Itag}});
    }
    const std::string Text = Rows.dump();
    const std::vector<std::uint8_t> Nonce = AesGcm::RandomBytes(AesGcm::NonceBytes);
    Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(Nonce, std::span<const std::uint8_t>(),
                                                            std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    const std::filesystem::path Path = Directory / "inventory.bin";
    std::filesystem::path Temp = Path;
    Temp += ".tmp";
    {
        std::ofstream File(Temp, std::ios::binary | std::ios::trunc);
        File.write(reinterpret_cast<const char*>(Nonce.data()), static_cast<std::streamsize>(Nonce.size()));
        File.write(reinterpret_cast<const char*>(Sealed->data()), static_cast<std::streamsize>(Sealed->size()));
    }
    std::error_code Ec;
    std::filesystem::rename(Temp, Path, Ec);
    return Ec ? MakeError(ErrorCode::IoError, "inventory write failed") : Result<void>{};
}

bool AudioCacheManager::IsCached(const std::string& VideoId) const {
    std::scoped_lock Lock(Mutex);
    return Entries.contains(VideoId);
}

Result<std::shared_ptr<IByteSource>> AudioCacheManager::Open(const std::string& VideoId) {
    std::scoped_lock Lock(Mutex);
    const auto It = Entries.find(VideoId);
    if (It == Entries.end()) {
        return MakeError(ErrorCode::NotFound, "not cached");
    }
    Result<std::shared_ptr<EncryptedByteSource>> Source = EncryptedByteSource::Open(FileFor(VideoId), Cipher);
    if (!Source) {
        // Corrupt or tampered: drop it so it's re-downloaded instead of failing forever.
        YTM_LOG(LogCache, Warning, "Cached file failed validation ({}); removing", Source.error().ToString());
        std::error_code Ec;
        std::filesystem::remove(FileFor(VideoId), Ec);
        Entries.erase(It);
        (void)SaveInventory();
        return std::unexpected(Source.error());
    }
    It->second.LastPlayedUnix = NowUnix();
    (void)SaveInventory();
    return std::shared_ptr<IByteSource>(std::move(*Source));
}

Result<void> AudioCacheManager::Store(const std::string& VideoId, const std::span<const std::uint8_t> Plaintext, const int Itag) {
    std::scoped_lock Lock(Mutex);
    if (Result<void> Written = EncryptedFile::Write(FileFor(VideoId), *Cipher, Plaintext); !Written) {
        return Written;
    }
    CacheEntry& Entry = Entries[VideoId];
    const bool bWasPinned = Entry.bPinned;
    Entry = {VideoId, Plaintext.size(), NowUnix(), bWasPinned, Itag};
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
    return SaveInventory();
}

Result<void> AudioCacheManager::Remove(const std::string& VideoId) {
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::remove(FileFor(VideoId), Ec);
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
        std::error_code Ec;
        std::filesystem::remove(FileFor(It->first), Ec);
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
    std::uint64_t Total = 0;
    for (const auto& [Id, E] : Entries) {
        Total += E.Bytes;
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
        std::error_code Ec;
        std::filesystem::remove(FileFor(Id), Ec);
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

} // namespace unsignedhx
