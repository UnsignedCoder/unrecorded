#include "engine/Public/Auth/AccountDirectory.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

namespace {
    /** accounts.json is tiny (a few hundred bytes); anything far larger is not ours. */
    constexpr std::uintmax_t MaxFileBytes = 64 * 1024;
    /** Format version written into the file. */
    constexpr int FormatVersion = 1;

    /** The listed, enabled row carrying Key, or null. */
    const AccountListEntry* FindListed(const std::vector<AccountListEntry>& List, const std::string_view Key) {
        if (Key.empty()) {
            return nullptr;
        }
        const auto It = std::ranges::find_if(List, [Key](const AccountListEntry& E) { return !E.bDisabled && E.AccountKey == Key; });
        return It == List.end() ? nullptr : &*It;
    }
} // namespace

bool AccountDirectory::IsValidUserId(const std::string_view Candidate) {
    if (Candidate.empty() || Candidate.size() > 64) {
        return false;
    }
    return std::ranges::all_of(Candidate, [](const char C) { return C >= '0' && C <= '9'; });
}

bool AccountDirectory::IsValidKey(const std::string_view Candidate) {
    if (Candidate.size() != 16) {
        return false;
    }
    return std::ranges::all_of(Candidate, [](const char C) { return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f'); });
}

std::string AccountDirectory::MakeAccountKey(const std::string_view UserId, const std::string_view PageId) {
    if (!IsValidUserId(UserId) || (!PageId.empty() && !AccountIdentity::IsValidPageId(PageId))) {
        return {};
    }
    const auto Digest = Hash::Sha256(std::format("gaia={}|pageid={}", UserId, PageId));
    return Hash::ToHex(std::span<const std::uint8_t>(Digest.data(), 8));
}

Result<AccountDirectory> AccountDirectory::FromJson(const nlohmann::json& Document) {
    if (!Document.is_object()) {
        return MakeError(ErrorCode::InvalidArgument, "accounts.json is not an object");
    }
    AccountDirectory Out;
    int Dropped = 0;
    if (const auto Owner = Document.find("legacy_owner"); Owner != Document.end()) {
        if (Owner->is_string() && IsValidKey(Owner->get<std::string>())) {
            Out.LegacyOwner = Owner->get<std::string>();
        } else if (!Owner->is_null()) {
            ++Dropped;
        }
    }
    if (const auto Known = Document.find("known"); Known != Document.end() && Known->is_array()) {
        for (const nlohmann::json& Row : *Known) {
            if (Out.Known.size() >= MaxEntries) {
                ++Dropped;
                continue;
            }
            if (!Row.is_object()) {
                ++Dropped;
                continue;
            }
            const auto AuthUser = Row.find("auth_user");
            const auto PageId = Row.find("page_id");
            const auto Key = Row.find("key");
            if (AuthUser == Row.end() || !AuthUser->is_number_integer() || Key == Row.end() || !Key->is_string() ||
                (PageId != Row.end() && !PageId->is_string())) {
                ++Dropped;
                continue;
            }
            const std::int64_t Index = AuthUser->get<std::int64_t>();
            Result<AccountIdentity> Identity = Index < 0 || Index > AccountIdentity::MaxAuthUser
                                                   ? Result<AccountIdentity>(MakeError(ErrorCode::InvalidArgument, "index"))
                                                   : AccountIdentity::Make(static_cast<int>(Index), PageId == Row.end() ? std::string() : PageId->get<std::string>());
            std::string KeyText = Key->get<std::string>();
            if (!Identity || !IsValidKey(KeyText)) {
                ++Dropped;
                continue;
            }
            // One person sits at one place, and one place holds one person: later duplicates lose.
            const bool bDuplicate = std::ranges::any_of(Out.Known, [&](const AccountDirectoryEntry& E) { return E.Identity == *Identity || E.Key == KeyText; });
            if (bDuplicate) {
                ++Dropped;
                continue;
            }
            Out.Known.push_back(AccountDirectoryEntry{std::move(*Identity), std::move(KeyText)});
        }
    } else if (Known != Document.end()) {
        ++Dropped;
    }
    // v16: accounts the user removed from Unrecorded (keys only).
    if (const auto Removed = Document.find("removed"); Removed != Document.end() && Removed->is_array()) {
        for (const nlohmann::json& Row : *Removed) {
            if (!Row.is_string() || !IsValidKey(Row.get<std::string>()) || Out.Removed.size() >= MaxEntries) {
                ++Dropped;
                continue;
            }
            std::string KeyText = Row.get<std::string>();
            if (std::ranges::find(Out.Removed, KeyText) == Out.Removed.end()) {
                Out.Removed.push_back(std::move(KeyText));
            }
        }
    } else if (Removed != Document.end()) {
        ++Dropped;
    }
    if (Dropped > 0) {
        YTM_LOG(LogAuth, Warning, "accounts.json: ignored {} invalid value(s)", Dropped); // values deliberately not logged
    }
    return Out;
}

nlohmann::json AccountDirectory::ToJson() const {
    nlohmann::json Rows = nlohmann::json::array();
    for (const AccountDirectoryEntry& E : Known) {
        Rows.push_back({{"auth_user", E.Identity.AuthUser}, {"page_id", E.Identity.PageId}, {"key", E.Key}});
    }
    nlohmann::json Out = {{"version", FormatVersion}, {"known", std::move(Rows)}};
    if (!LegacyOwner.empty()) {
        Out["legacy_owner"] = LegacyOwner;
    }
    if (!Removed.empty()) {
        Out["removed"] = Removed;
    }
    return Out;
}

AccountDirectory AccountDirectory::Load(const std::filesystem::path& File) {
    std::error_code Ec;
    const std::uintmax_t Size = std::filesystem::file_size(File, Ec);
    if (Ec) {
        return {}; // first run, or never fetched a list
    }
    if (Size > MaxFileBytes) {
        YTM_LOG(LogAuth, Warning, "accounts.json is too large ({} bytes); ignoring it", Size);
        return {};
    }
    std::ifstream In(File, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    Result<nlohmann::json> Parsed = ParseJson(Text, JsonLimits{.MaxDepth = 8, .MaxBytes = MaxFileBytes});
    if (!Parsed) {
        YTM_LOG(LogAuth, Warning, "accounts.json unreadable ({}); starting without the account mapping", Parsed.error().ToString());
        return {};
    }
    Result<AccountDirectory> Directory = FromJson(*Parsed);
    if (!Directory) {
        YTM_LOG(LogAuth, Warning, "accounts.json ignored: {}", Directory.error().Message);
        return {};
    }
    return std::move(*Directory);
}

Result<void> AccountDirectory::Save(const std::filesystem::path& File) const {
    const std::string Text = ToJson().dump(2);
    return WriteFileAtomic(File, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

bool AccountDirectory::Update(const std::vector<AccountListEntry>& List) {
    std::vector<AccountDirectoryEntry> Fresh;
    for (const AccountListEntry& E : List) {
        if (Fresh.size() >= MaxEntries || !IsValidKey(E.AccountKey)) {
            continue;
        }
        const bool bDuplicate = std::ranges::any_of(Fresh, [&E](const AccountDirectoryEntry& F) { return F.Identity == E.Identity || F.Key == E.AccountKey; });
        if (!bDuplicate) {
            Fresh.push_back(AccountDirectoryEntry{E.Identity, E.AccountKey});
        }
    }
    bool bChanged = false;
    // A list without any key (parser drift) keeps the last mapping: forgetting it would rename files.
    if (!Fresh.empty() && Fresh != Known) {
        Known = std::move(Fresh);
        bChanged = true;
    }
    if (LegacyOwner.empty()) {
        // Every version before stable keys wrote the unsuffixed files as AuthUser 0, no brand.
        const auto Owner = std::ranges::find_if(List, [](const AccountListEntry& E) { return E.Identity.IsDefault() && IsValidKey(E.AccountKey); });
        if (Owner != List.end()) {
            LegacyOwner = Owner->AccountKey;
            bChanged = true;
        }
    }
    return bChanged;
}

std::string AccountDirectory::KeyOf(const AccountIdentity& Identity) const {
    const auto It = std::ranges::find_if(Known, [&Identity](const AccountDirectoryEntry& E) { return E.Identity == Identity; });
    return It == Known.end() ? std::string() : It->Key;
}

std::optional<AccountIdentity> AccountDirectory::IdentityOf(const std::string_view Key) const {
    const auto It = std::ranges::find_if(Known, [Key](const AccountDirectoryEntry& E) { return E.Key == Key; });
    if (It == Known.end()) {
        return std::nullopt;
    }
    return It->Identity;
}

bool AccountDirectory::IsRemoved(const std::string_view Key) const {
    return !Key.empty() && std::ranges::find(Removed, Key) != Removed.end();
}

bool AccountDirectory::MarkRemoved(const std::string_view Key) {
    if (!IsValidKey(Key) || IsRemoved(Key) || Removed.size() >= MaxEntries) {
        return false;
    }
    Removed.emplace_back(Key);
    return true;
}

bool AccountDirectory::Restore(const std::string_view Key) {
    const auto It = std::ranges::find(Removed, Key);
    if (It == Removed.end()) {
        return false;
    }
    Removed.erase(It);
    return true;
}

std::string AccountDirectory::SuffixOfKey(const std::string_view Key) const {
    if (!IsValidKey(Key) || LegacyOwner.empty()) {
        return {};
    }
    return Key == LegacyOwner ? std::string() : "-" + std::string(Key);
}

std::string AccountDirectory::StorageSuffix(const AccountIdentity& Identity) const {
    const std::string Key = KeyOf(Identity);
    if (Key.empty() || LegacyOwner.empty()) {
        return Identity.StorageSuffix(); // no mapping yet: the index-based names of 1.7.3
    }
    return Key == LegacyOwner ? std::string() : "-" + Key;
}

StartIdentityChoice AccountDirectory::ChooseStartIdentity(const std::string_view DefaultKey, const AccountIdentity& Remembered, const AccountDirectory& Cached,
                                                          const std::vector<AccountListEntry>& List) {
    StartIdentityChoice Out;
    Out.Target = Remembered;
    if (!DefaultKey.empty()) {
        if (const AccountListEntry* Default = FindListed(List, DefaultKey)) {
            Out.Target = Default->Identity;
            Out.Why = StartIdentityChoice::Rule::Default;
            return Out;
        }
        Out.bDefaultMissing = true;
    }

    const bool bListHasKeys = std::ranges::any_of(List, [](const AccountListEntry& E) { return !E.AccountKey.empty(); });
    const auto RowAt = std::ranges::find_if(List, [&Remembered](const AccountListEntry& E) { return E.Identity == Remembered; });
    const bool bRowAtIndexHasNoKey = RowAt != List.end() && RowAt->AccountKey.empty();
    const std::string RememberedKey = Cached.KeyOf(Remembered);
    if (!RememberedKey.empty() && bListHasKeys && !bRowAtIndexHasNoKey) {
        // Follow the person, not the index.
        if (const AccountListEntry* Same = FindListed(List, RememberedKey)) {
            Out.Target = Same->Identity;
            Out.Why = Same->Identity == Remembered ? StartIdentityChoice::Rule::Remembered : StartIdentityChoice::Rule::Reanchored;
            return Out;
        }
        Out.Why = StartIdentityChoice::Rule::Fallback;
        Out.bDegraded = true;
        if (Remembered.IsBrand()) {
            if (Result<AccountIdentity> OwnerAtTheTime = AccountIdentity::Make(Remembered.AuthUser); OwnerAtTheTime) {
                if (const AccountListEntry* Owner = FindListed(List, Cached.KeyOf(*OwnerAtTheTime))) {
                    Out.Target = Owner->Identity;
                    return Out;
                }
            }
        }
        Out.Target = AccountIdentity{};
        return Out;
    }

    // No key for the remembered identity: the index-based stale rule of 1.7.3.
    if (const std::optional<AccountIdentity> Fallback = AccountManager::ChooseFallback(Remembered, List)) {
        Out.Target = *Fallback;
        Out.Why = StartIdentityChoice::Rule::Fallback;
        Out.bDegraded = true;
    }
    return Out;
}

} // namespace unsignedhx
