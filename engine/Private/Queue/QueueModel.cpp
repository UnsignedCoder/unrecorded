#include "engine/Public/Queue/QueueModel.h"

#include <algorithm>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace unsignedhx {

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
    for (const Track& T : Tracks) {
        const QueueItem Item{T, NextId(), true, Source};
        Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(Insert++), Item);
        OriginalOrder.push_back(Item.ItemId);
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

std::optional<QueueItem> QueueModel::PeekNext() const {
    std::scoped_lock Lock(Mutex);
    if (Items.empty()) {
        return std::nullopt;
    }
    switch (Repeat) {
        case RepeatMode::One: return Items[Current];
        case RepeatMode::All: return Items[(Current + 1) % Items.size()];
        case RepeatMode::Off: return Current + 1 < Items.size() ? std::optional<QueueItem>(Items[Current + 1]) : std::nullopt;
    }
    return std::nullopt;
}

std::optional<QueueItem> QueueModel::Next() {
    std::scoped_lock Lock(Mutex);
    if (Items.empty()) {
        return std::nullopt;
    }
    switch (Repeat) {
        case RepeatMode::One:
            break;
        case RepeatMode::All:
            Current = (Current + 1) % Items.size();
            break;
        case RepeatMode::Off:
            if (Current + 1 >= Items.size()) {
                return std::nullopt;
            }
            ++Current;
            break;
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

void QueueModel::FromJson(const nlohmann::json& Json) {
    std::scoped_lock Lock(Mutex);
    Items.clear();
    OriginalOrder.clear();
    Current = 0;
    if (!Json.is_object() || Json.value("version", 0) != 1 || !Json.contains("items") || !Json["items"].is_array()) {
        Touch();
        return;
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
}

} // namespace unsignedhx
