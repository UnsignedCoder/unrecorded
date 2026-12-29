#include "engine/Public/Queue/QueueModel.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include <nlohmann/json.hpp>

namespace unsignedhx {

std::string RadioPlaylistFor(const std::string_view VideoId) {
    const bool bValid = VideoId.size() == 11 && std::ranges::all_of(VideoId, [](const char C) {
        return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' || C == '_';
    });
    return bValid ? "RDAMVM" + std::string(VideoId) : std::string();
}

namespace {
    using JsonPredicate = bool (nlohmann::json::*)() const noexcept;

    /** True if Key is absent from Object, or present with the type Is checks. */
    bool AbsentOr(const nlohmann::json& Object, const char* Key, const JsonPredicate Is) {
        const auto It = Object.find(Key);
        return It == Object.end() || ((*It).*Is)();
    }

    /** {"id": string, "name": string}, both optional (ArtistRef / AlbumRef). */
    bool IsValidRef(const nlohmann::json& Ref) {
        return Ref.is_object() && AbsentOr(Ref, "id", &nlohmann::json::is_string) && AbsentOr(Ref, "name", &nlohmann::json::is_string);
    }

    /** Every field ToJson(Track) writes, with its type. A wrong type anywhere rejects the track. */
    bool IsValidTrack(const nlohmann::json& T) {
        if (!T.is_object()) {
            return false;
        }
        const auto Id = T.find("video_id");
        if (Id == T.end() || !Id->is_string()) {
            return false;
        }
        for (const char* Key : {"title", "duration_label", "thumbnail_url", "set_video_id", "like_status"}) {
            if (!AbsentOr(T, Key, &nlohmann::json::is_string)) {
                return false;
            }
        }
        if (!AbsentOr(T, "duration_seconds", &nlohmann::json::is_number_integer) || !AbsentOr(T, "explicit", &nlohmann::json::is_boolean) ||
            !AbsentOr(T, "is_available", &nlohmann::json::is_boolean)) {
            return false;
        }
        if (const auto Artists = T.find("artists"); Artists != T.end()) {
            if (!Artists->is_array() || !std::ranges::all_of(*Artists, IsValidRef)) {
                return false;
            }
        }
        if (const auto Album = T.find("album"); Album != T.end() && !IsValidRef(*Album)) {
            return false;
        }
        if (const auto Tokens = T.find("feedback_tokens"); Tokens != T.end()) {
            if (!Tokens->is_object() || !AbsentOr(*Tokens, "add", &nlohmann::json::is_string) || !AbsentOr(*Tokens, "remove", &nlohmann::json::is_string)) {
                return false;
            }
        }
        return true;
    }

    /** Full shape check of a persisted queue (ToJson's output), before anything is read from it. */
    bool IsValidQueue(const nlohmann::json& Json) {
        if (!Json.is_object()) {
            return false;
        }
        const auto Version = Json.find("version");
        const auto Items = Json.find("items");
        if (Version == Json.end() || !Version->is_number_integer() || Version->get<std::int64_t>() != 1 || Items == Json.end() || !Items->is_array()) {
            return false;
        }
        for (const auto& Row : *Items) {
            const bool bRowOk = Row.is_object() && Row.contains("track") && IsValidTrack(Row["track"]) && AbsentOr(Row, "id", &nlohmann::json::is_number_unsigned) &&
                                AbsentOr(Row, "user", &nlohmann::json::is_boolean) && AbsentOr(Row, "source", &nlohmann::json::is_string);
            if (!bRowOk) {
                return false;
            }
        }
        if (!AbsentOr(Json, "current", &nlohmann::json::is_number_unsigned) || !AbsentOr(Json, "shuffled", &nlohmann::json::is_boolean) ||
            !AbsentOr(Json, "repeat", &nlohmann::json::is_number_integer)) {
            return false;
        }
        if (const auto C = Json.find("context"); C != Json.end()) {
            const bool bContextOk = C->is_object() && AbsentOr(*C, "type", &nlohmann::json::is_number_integer) && AbsentOr(*C, "id", &nlohmann::json::is_string) &&
                                    AbsentOr(*C, "title", &nlohmann::json::is_string) && AbsentOr(*C, "radio", &nlohmann::json::is_string);
            if (!bContextOk) {
                return false;
            }
        }
        if (const auto Order = Json.find("original_order"); Order != Json.end()) {
            if (!Order->is_array() || !std::ranges::all_of(*Order, [](const nlohmann::json& Id) { return Id.is_number_unsigned(); })) {
                return false;
            }
        }
        return true;
    }
} // namespace

void QueueModel::SetQueue(const std::vector<Track>& Tracks, const std::size_t StartIndex, QueueContext InContext) {
    std::scoped_lock Lock(Mutex);
    Items.clear();
    for (const Track& T : Tracks) {
        Items.push_back({T, NextId(), false, "context"});
    }
    Current = Tracks.empty() ? 0 : std::min(StartIndex, Tracks.size() - 1);
    Context = std::move(InContext);
    OriginalOrder.clear();
    if (bShuffled) {
        // Keep shuffle on across a new context: shuffle the new upcoming items.
        for (const QueueItem& I : Items) { OriginalOrder.push_back(I.ItemId); }
        if (!Items.empty()) {
            std::swap(Items[0], Items[Current]);
            Current = 0;
            std::shuffle(Items.begin() + 1, Items.end(), Random);
        }
    }
    Touch();
}

void QueueModel::PlayNext(const std::vector<Track>& Tracks, const std::string& Source) {
    std::scoped_lock Lock(Mutex);
    std::size_t Insert = Items.empty() ? 0 : Current + 1;
    while (Insert < Items.size() && Items[Insert].bUserAdded) {
        ++Insert; // after earlier "play next" items, so they keep their order
    }
    // Shuffled, remember them right after the current track (and earlier "play next" items) in the
    // original order too, so turning shuffle off still plays them next instead of moving them to
    // the end of the queue (review batch 4).
    std::size_t OriginalInsert = OriginalOrder.size();
    if (bShuffled && !Items.empty()) {
        const std::uint64_t CurrentId = Items[Current].ItemId;
        const auto CurrentAt = std::ranges::find(OriginalOrder, CurrentId);
        if (CurrentAt != OriginalOrder.end()) {
            std::unordered_set<std::uint64_t> UserAddedIds;
            for (const QueueItem& I : Items) {
                if (I.bUserAdded) { UserAddedIds.insert(I.ItemId); }
            }
            OriginalInsert = static_cast<std::size_t>(CurrentAt - OriginalOrder.begin()) + 1;
            while (OriginalInsert < OriginalOrder.size() && UserAddedIds.contains(OriginalOrder[OriginalInsert])) {
                ++OriginalInsert;
            }
        }
    }
    for (const Track& T : Tracks) {
        const QueueItem Item{T, NextId(), true, Source};
        Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(Insert++), Item);
        OriginalOrder.insert(OriginalOrder.begin() + static_cast<std::ptrdiff_t>(OriginalInsert++), Item.ItemId);
    }
    Touch();
}

void QueueModel::AddToQueue(const std::vector<Track>& Tracks, const std::string& Source) {
    std::scoped_lock Lock(Mutex);
    for (const Track& T : Tracks) {
        Items.push_back({T, NextId(), true, Source});
        OriginalOrder.push_back(Items.back().ItemId);
    }
    Touch();
}

bool QueueModel::ExtendContext(const QueueContext::Kind Type, const std::string& ContextId, const std::vector<Track>& Tracks) {
    std::scoped_lock Lock(Mutex);
    if (Items.empty() || ContextId.empty() || Context.Type != Type || Context.Id != ContextId) {
        return false; // the user has moved on to something else
    }
    if (Tracks.empty()) {
        return true;
    }
    // Unshuffled, the new tracks go right after the last context item, before anything the
    // user or a radio added at the end.
    std::size_t Insert = Current + 1;
    for (std::size_t I = Items.size(); I > Current + 1; --I) {
        if (Items[I - 1].Source == "context") {
            Insert = I;
            break;
        }
    }
    // Shuffled, they're scattered through the upcoming items, and remembered after the last
    // context item of the original order so turning shuffle off puts them in playlist order.
    std::size_t OriginalInsert = OriginalOrder.size();
    if (bShuffled) {
        std::unordered_set<std::uint64_t> ContextIds;
        for (const QueueItem& I : Items) {
            if (I.Source == "context") { ContextIds.insert(I.ItemId); }
        }
        for (std::size_t I = OriginalOrder.size(); I > 0; --I) {
            if (ContextIds.contains(OriginalOrder[I - 1])) {
                OriginalInsert = I;
                break;
            }
        }
    }
    for (const Track& T : Tracks) {
        const QueueItem Item{T, NextId(), false, "context"};
        if (bShuffled) {
            const std::size_t At = std::uniform_int_distribution<std::size_t>(Current + 1, Items.size())(Random);
            Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(At), Item);
            OriginalOrder.insert(OriginalOrder.begin() + static_cast<std::ptrdiff_t>(OriginalInsert++), Item.ItemId);
        } else {
            Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(Insert++), Item);
        }
    }
    Touch();
    return true;
}

void QueueModel::AppendRadio(const std::vector<Track>& Tracks) {
    std::scoped_lock Lock(Mutex);
    for (const Track& T : Tracks) {
        Items.push_back({T, NextId(), false, "radio"});
        OriginalOrder.push_back(Items.back().ItemId);
    }
    Touch();
}

bool QueueModel::Move(const std::size_t From, const std::size_t To) {
    std::scoped_lock Lock(Mutex);
    if (From >= Items.size() || To >= Items.size() || From == To) {
        return false;
    }
    const std::uint64_t CurrentId = Items[Current].ItemId;
    QueueItem Item = std::move(Items[From]);
    Items.erase(Items.begin() + static_cast<std::ptrdiff_t>(From));
    Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(To), std::move(Item));
    Current = static_cast<std::size_t>(std::ranges::find_if(Items, [&](const QueueItem& I) { return I.ItemId == CurrentId; }) - Items.begin());
    Touch();
    return true;
}

bool QueueModel::Remove(const std::size_t Index) {
    std::scoped_lock Lock(Mutex);
    if (Index >= Items.size()) {
        return false;
    }
    std::erase(OriginalOrder, Items[Index].ItemId);
    Items.erase(Items.begin() + static_cast<std::ptrdiff_t>(Index));
    if (Index < Current || (Current > 0 && Current >= Items.size())) {
        --Current;
    }
    Touch();
    return true;
}

Result<std::vector<std::uint64_t>> QueueModel::InsertUpcoming(const std::vector<Track>& Tracks, const std::size_t UpcomingOffset, const std::string& Source,
                                                               const std::uint64_t ExpectedRevision) {
    std::scoped_lock Lock(Mutex);
    if (Revision != ExpectedRevision) {
        return MakeError(ErrorCode::InvalidState, "the queue changed since it was read");
    }
    const std::size_t First = Items.empty() ? 0 : Current + 1;
    if (First + UpcomingOffset > Items.size()) {
        return MakeError(ErrorCode::InvalidArgument, "position is past the end of the queue");
    }
    std::vector<std::uint64_t> Added;
    std::size_t Insert = First + UpcomingOffset;
    for (const Track& T : Tracks) {
        const QueueItem Item{T, NextId(), true, Source};
        Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(Insert++), Item);
        OriginalOrder.push_back(Item.ItemId);
        Added.push_back(Item.ItemId);
    }
    Touch();
    return Added;
}

Result<void> QueueModel::ReplaceUpcoming(const std::vector<Track>& Tracks, const std::string& Source, const std::uint64_t ExpectedRevision) {
    std::scoped_lock Lock(Mutex);
    if (Revision != ExpectedRevision) {
        return MakeError(ErrorCode::InvalidState, "the queue changed since it was read");
    }
    std::vector<QueueItem> Kept;
    if (!Items.empty()) {
        Kept.push_back(Items[Current]);
    }
    for (const Track& T : Tracks) {
        Kept.push_back({T, NextId(), true, Source});
    }
    Items = std::move(Kept);
    Current = 0;
    OriginalOrder.clear();
    for (const QueueItem& I : Items) {
        OriginalOrder.push_back(I.ItemId);
    }
    Touch();
    return {};
}

std::size_t QueueModel::RemoveItems(const std::vector<std::uint64_t>& ItemIds) {
    std::scoped_lock Lock(Mutex);
    if (Items.empty()) {
        return 0;
    }
    const std::uint64_t CurrentId = Items[Current].ItemId;
    const std::unordered_set<std::uint64_t> Doomed(ItemIds.begin(), ItemIds.end());
    const std::size_t Before = Items.size();
    // Never the item that is playing: undo must not cut the music the user is hearing.
    std::erase_if(Items, [&](const QueueItem& I) { return I.ItemId != CurrentId && Doomed.contains(I.ItemId); });
    std::erase_if(OriginalOrder, [&](const std::uint64_t Id) { return Id != CurrentId && Doomed.contains(Id); });
    Current = static_cast<std::size_t>(std::ranges::find_if(Items, [&](const QueueItem& I) { return I.ItemId == CurrentId; }) - Items.begin());
    const std::size_t Removed = Before - Items.size();
    if (Removed > 0) {
        Touch();
    }
    return Removed;
}

void QueueModel::ClearUpcoming() {
    std::scoped_lock Lock(Mutex);
    if (Items.empty()) {
        return;
    }
    QueueItem Keep = Items[Current];
    Items = {Keep};
    OriginalOrder = {Keep.ItemId};
    Current = 0;
    Touch();
}

bool QueueModel::JumpTo(const std::size_t Index) {
    std::scoped_lock Lock(Mutex);
    if (Index >= Items.size()) {
        return false;
    }
    Current = Index;
    Touch();
    return true;
}

std::optional<std::size_t> QueueModel::NextIndexLocked() const {
    if (Items.empty()) {
        return std::nullopt;
    }
    switch (Repeat) {
        case RepeatMode::One: return Current;
        case RepeatMode::All: return (Current + 1) % Items.size();
        case RepeatMode::Off: return Current + 1 < Items.size() ? std::optional<std::size_t>(Current + 1) : std::nullopt;
    }
    return std::nullopt;
}

std::optional<QueueItem> QueueModel::PeekNext() const {
    std::scoped_lock Lock(Mutex);
    const std::optional<std::size_t> Index = NextIndexLocked();
    return Index ? std::optional<QueueItem>(Items[*Index]) : std::nullopt;
}

std::optional<QueueItem> QueueModel::Next() {
    std::scoped_lock Lock(Mutex);
    const std::optional<std::size_t> Index = NextIndexLocked();
    if (!Index) {
        return std::nullopt;
    }
    Current = *Index;
    Touch();
    return Items[Current];
}

std::optional<QueueItem> QueueModel::AdvanceTo(const std::uint64_t ItemId) {
    std::scoped_lock Lock(Mutex);
    if (const std::optional<std::size_t> Index = NextIndexLocked(); Index && Items[*Index].ItemId == ItemId) {
        Current = *Index;
    } else {
        const auto It = std::ranges::find_if(Items, [&](const QueueItem& I) { return I.ItemId == ItemId; });
        if (It == Items.end()) {
            return std::nullopt;
        }
        Current = static_cast<std::size_t>(It - Items.begin());
    }
    Touch();
    return Items[Current];
}

std::optional<QueueItem> QueueModel::Previous() {
    std::scoped_lock Lock(Mutex);
    if (Items.empty()) {
        return std::nullopt;
    }
    if (Current == 0) {
        if (Repeat != RepeatMode::All) {
            return Items[0];
        }
        Current = Items.size() - 1;
    } else {
        --Current;
    }
    Touch();
    return Items[Current];
}

void QueueModel::SetShuffle(const bool bEnabled) {
    std::scoped_lock Lock(Mutex);
    if (bEnabled == bShuffled) {
        return;
    }
    bShuffled = bEnabled;
    if (Items.empty()) {
        Touch();
        return;
    }
    const std::uint64_t CurrentId = Items[Current].ItemId;
    if (bEnabled) {
        OriginalOrder.clear();
        for (const QueueItem& I : Items) { OriginalOrder.push_back(I.ItemId); }
        // Current track first, everything else shuffled after it.
        std::swap(Items[0], Items[Current]);
        Current = 0;
        std::shuffle(Items.begin() + 1, Items.end(), Random);
    } else {
        std::unordered_map<std::uint64_t, std::size_t> Rank;
        for (std::size_t I = 0; I < OriginalOrder.size(); ++I) { Rank[OriginalOrder[I]] = I; }
        std::ranges::stable_sort(Items, [&](const QueueItem& A, const QueueItem& B) {
            const auto RA = Rank.find(A.ItemId), RB = Rank.find(B.ItemId);
            const std::size_t KA = RA == Rank.end() ? SIZE_MAX : RA->second, KB = RB == Rank.end() ? SIZE_MAX : RB->second;
            return KA < KB;
        });
        Current = static_cast<std::size_t>(std::ranges::find_if(Items, [&](const QueueItem& I) { return I.ItemId == CurrentId; }) - Items.begin());
    }
    Touch();
}

void QueueModel::SetRepeat(const RepeatMode Mode) {
    std::scoped_lock Lock(Mutex);
    Repeat = Mode;
    Touch();
}

bool QueueModel::IsShuffled() const { std::scoped_lock Lock(Mutex); return bShuffled; }
RepeatMode QueueModel::GetRepeat() const { std::scoped_lock Lock(Mutex); return Repeat; }
std::size_t QueueModel::GetCurrentIndex() const { std::scoped_lock Lock(Mutex); return Current; }
std::vector<QueueItem> QueueModel::GetItems() const { std::scoped_lock Lock(Mutex); return Items; }
QueueContext QueueModel::GetContext() const { std::scoped_lock Lock(Mutex); return Context; }
std::uint64_t QueueModel::GetRevision() const { std::scoped_lock Lock(Mutex); return Revision; }
void QueueModel::SeedForTests(const std::uint32_t Seed) { std::scoped_lock Lock(Mutex); Random.seed(Seed); }

std::optional<QueueItem> QueueModel::GetCurrent() const {
    std::scoped_lock Lock(Mutex);
    return Items.empty() ? std::nullopt : std::optional<QueueItem>(Items[Current]);
}

bool QueueModel::NeedsMore(const std::size_t Threshold) const {
    std::scoped_lock Lock(Mutex);
    const std::size_t Remaining = Items.empty() ? 0 : Items.size() - Current - 1;
    return Repeat == RepeatMode::Off && Remaining < Threshold && !Context.RadioPlaylistId.empty();
}

nlohmann::json QueueModel::ToJson() const {
    std::scoped_lock Lock(Mutex);
    nlohmann::json Rows = nlohmann::json::array();
    for (const QueueItem& I : Items) {
        Rows.push_back({{"track", unsignedhx::ToJson(I.Song)}, {"id", I.ItemId}, {"user", I.bUserAdded}, {"source", I.Source}});
    }
    return {{"version", 1},
            {"items", Rows},
            {"current", Current},
            {"context", {{"type", static_cast<int>(Context.Type)}, {"id", Context.Id}, {"title", Context.Title}, {"radio", Context.RadioPlaylistId}}},
            {"shuffled", bShuffled},
            {"repeat", static_cast<int>(Repeat)},
            {"original_order", OriginalOrder}};
}

Result<void> QueueModel::FromJson(const nlohmann::json& Json) {
    std::scoped_lock Lock(Mutex);
    Items.clear();
    OriginalOrder.clear();
    Current = 0;
    // nlohmann's value()/get() throw on a type mismatch; check the whole shape first so a
    // hand-edited or hostile queue.json can't crash startup.
    if (!IsValidQueue(Json)) {
        Context = {};
        bShuffled = false;
        Repeat = RepeatMode::Off;
        Touch();
        return MakeError(ErrorCode::SchemaViolation, "queue.json has an unexpected shape");
    }
    for (const auto& Row : Json["items"]) {
        QueueItem Item{TrackFromJson(Row.value("track", nlohmann::json::object())), Row.value("id", std::uint64_t{0}), Row.value("user", false),
                       Row.value("source", std::string("context"))};
        if (!Item.Song.VideoId.empty()) {
            LastItemId = std::max(LastItemId, Item.ItemId);
            Items.push_back(std::move(Item));
        }
    }
    Current = std::min<std::size_t>(Json.value("current", std::size_t{0}), Items.empty() ? 0 : Items.size() - 1);
    if (const auto& C = Json.value("context", nlohmann::json::object()); C.is_object()) {
        Context.Type = static_cast<QueueContext::Kind>(std::clamp(C.value("type", 0), 0, 6));
        Context.Id = C.value("id", "");
        Context.Title = C.value("title", "");
        Context.RadioPlaylistId = C.value("radio", "");
    }
    bShuffled = Json.value("shuffled", false);
    Repeat = static_cast<RepeatMode>(std::clamp(Json.value("repeat", 0), 0, 2));
    if (Json.contains("original_order") && Json["original_order"].is_array()) {
        for (const auto& Id : Json["original_order"]) {
            if (Id.is_number_unsigned()) { OriginalOrder.push_back(Id.get<std::uint64_t>()); }
        }
    }
    Touch();
    return {};
}

} // namespace unsignedhx
