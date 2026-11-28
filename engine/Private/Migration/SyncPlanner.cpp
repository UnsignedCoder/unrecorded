#include "engine/Public/Migration/SyncPlanner.h"

#include <algorithm>
#include <format>
#include <map>
#include <set>

#include <nlohmann/json.hpp>

#include "engine/Public/Migration/MigrationTypes.h"

namespace unsignedhx {

int SyncPlan::Removals() const {
    return static_cast<int>(std::ranges::count_if(Changes, [](const SyncChange& C) { return C.Op == SyncOp::RemoveFromYtm || C.Op == SyncOp::RemoveFromSpotify; }));
}

int SyncPlan::Additions() const { return static_cast<int>(Changes.size()) - Removals(); }

namespace SyncPlanner {

namespace {
    std::map<std::string, const SyncItem*> Index(const std::vector<SyncItem>& Items) {
        std::map<std::string, const SyncItem*> Out;
        for (const SyncItem& I : Items) {
            Out.try_emplace(I.Id, &I);
        }
        return Out;
    }

    SyncChange Make(const SyncOp Op, const std::string& SpotifyId, const std::string& VideoId, const SyncItem* Display, const std::string& SetVideoId = {}) {
        SyncChange C;
        C.Op = Op;
        C.SpotifyId = SpotifyId;
        C.VideoId = VideoId;
        C.SetVideoId = SetVideoId;
        if (Display) {
            C.Title = Display->Title;
            C.Artists = Display->Artists;
        }
        return C;
    }

    /** Adds first, then removals: if the run stops half-way, nothing was lost. */
    void Order(std::vector<SyncChange>& Changes) {
        std::ranges::stable_partition(Changes, [](const SyncChange& C) { return C.Op == SyncOp::AddToYtm || C.Op == SyncOp::AddToSpotify; });
    }
} // namespace

SyncPlan PlanTwoWay(const std::vector<SyncLink>& Baseline, const std::vector<SyncItem>& Spotify, const std::vector<SyncItem>& Ytm, const MapFn& SpotifyToYtm,
                    const MapFn& YtmToSpotify) {
    SyncPlan Plan;
    const auto S = Index(Spotify);
    const auto Y = Index(Ytm);
    std::set<std::string> BaseS;
    std::set<std::string> BaseY;
    for (const SyncLink& L : Baseline) {
        BaseS.insert(L.SpotifyId);
        BaseY.insert(L.VideoId);
    }

    std::vector<SyncLink> Kept;
    std::vector<SyncChange> Removes;
    for (const SyncLink& L : Baseline) {
        const bool bInS = S.contains(L.SpotifyId);
        const bool bInY = Y.contains(L.VideoId);
        if (bInS && bInY) {
            Kept.push_back(L);
        } else if (!bInS && bInY) {
            const SyncItem* Item = Y.at(L.VideoId);
            Removes.push_back(Make(SyncOp::RemoveFromYtm, L.SpotifyId, L.VideoId, Item, Item->SetVideoId));
        } else if (bInS && !bInY) {
            Removes.push_back(Make(SyncOp::RemoveFromSpotify, L.SpotifyId, L.VideoId, S.at(L.SpotifyId)));
        }
        // Gone from both: the user removed it twice; the link just goes.
    }

    std::vector<SyncLink> NewLinks;
    std::vector<SyncChange> Adds;
    std::set<std::string> LinkedS;
    std::set<std::string> LinkedY;
    for (const SyncLink& L : Kept) {
        LinkedS.insert(L.SpotifyId);
        LinkedY.insert(L.VideoId);
    }
    for (const SyncItem& Item : Spotify) {
        if (BaseS.contains(Item.Id) || LinkedS.contains(Item.Id)) {
            continue;
        }
        const std::optional<std::string> VideoId = SpotifyToYtm(Item);
        if (!VideoId || VideoId->empty()) {
            Plan.UnmatchedFromSpotify.push_back(Item);
            continue;
        }
        LinkedS.insert(Item.Id);
        if (Y.contains(*VideoId)) {
            if (LinkedY.insert(*VideoId).second) {
                NewLinks.push_back({Item.Id, *VideoId});
                if (!BaseY.contains(*VideoId)) {
                    Plan.Notes.push_back(std::format("\"{}\" was added on both sides; kept once", Item.Title));
                }
            }
            continue;
        }
        if (LinkedY.insert(*VideoId).second) {
            NewLinks.push_back({Item.Id, *VideoId});
            Adds.push_back(Make(SyncOp::AddToYtm, Item.Id, *VideoId, &Item));
        }
    }
    for (const SyncItem& Item : Ytm) {
        if (BaseY.contains(Item.Id) || LinkedY.contains(Item.Id)) {
            continue;
        }
        const std::optional<std::string> SpotifyId = YtmToSpotify(Item);
        if (!SpotifyId || SpotifyId->empty()) {
            Plan.UnmatchedFromYtm.push_back(Item);
            continue;
        }
        LinkedY.insert(Item.Id);
        if (S.contains(*SpotifyId)) {
            if (LinkedS.insert(*SpotifyId).second) {
                NewLinks.push_back({*SpotifyId, Item.Id});
                if (!BaseS.contains(*SpotifyId)) {
                    Plan.Notes.push_back(std::format("\"{}\" was added on both sides; kept once", Item.Title));
                }
            }
            continue;
        }
        if (LinkedS.insert(*SpotifyId).second) {
            NewLinks.push_back({*SpotifyId, Item.Id});
            Adds.push_back(Make(SyncOp::AddToSpotify, *SpotifyId, Item.Id, &Item));
        }
    }

    // Add wins over remove: a removal of a song that is being (re)linked or added is dropped.
    std::vector<SyncChange> KeptRemoves;
    for (const SyncChange& R : Removes) {
        const bool bConflict = R.Op == SyncOp::RemoveFromYtm ? LinkedY.contains(R.VideoId) : LinkedS.contains(R.SpotifyId);
        if (bConflict) {
            Plan.Notes.push_back(std::format("\"{}\" was removed on one side and added again on the other; it was kept on both", R.Title));
            // The re-added counterpart already has its new link; nothing else to do.
            continue;
        }
        KeptRemoves.push_back(R);
    }

    Plan.Changes = std::move(Adds);
    Plan.Changes.insert(Plan.Changes.end(), KeptRemoves.begin(), KeptRemoves.end());
    Order(Plan.Changes);
    Plan.NewBaseline = std::move(Kept);
    Plan.NewBaseline.insert(Plan.NewBaseline.end(), NewLinks.begin(), NewLinks.end());
    return Plan;
}

SyncPlan PlanFromSource(const SyncSide Source, const std::vector<SyncItem>& Spotify, const std::vector<SyncItem>& Ytm, const MapFn& SpotifyToYtm,
                        const MapFn& YtmToSpotify) {
    SyncPlan Plan;
    const bool bFromYtm = Source == SyncSide::YouTubeMusic;
    const std::vector<SyncItem>& From = bFromYtm ? Ytm : Spotify;
    const std::vector<SyncItem>& To = bFromYtm ? Spotify : Ytm;
    const MapFn& Forward = bFromYtm ? YtmToSpotify : SpotifyToYtm;
    const MapFn& Back = bFromYtm ? SpotifyToYtm : YtmToSpotify;
    const auto ToIndex = Index(To);
    const auto FromIndex = Index(From);
    std::set<std::string> LinkedTo;
    std::set<std::string> LinkedFrom;
    const auto Link = [&](const std::string& FromId, const std::string& ToId) {
        Plan.NewBaseline.push_back(bFromYtm ? SyncLink{ToId, FromId} : SyncLink{FromId, ToId});
        LinkedTo.insert(ToId);
        LinkedFrom.insert(FromId);
    };
    for (const SyncItem& Item : From) {
        const std::optional<std::string> Counterpart = Forward(Item);
        if (!Counterpart || Counterpart->empty()) {
            (bFromYtm ? Plan.UnmatchedFromYtm : Plan.UnmatchedFromSpotify).push_back(Item);
            continue;
        }
        if (LinkedTo.contains(*Counterpart)) {
            continue; // two source songs map to one: keep one copy
        }
        if (!ToIndex.contains(*Counterpart)) {
            Plan.Changes.push_back(bFromYtm ? Make(SyncOp::AddToSpotify, *Counterpart, Item.Id, &Item) : Make(SyncOp::AddToYtm, Item.Id, *Counterpart, &Item));
        }
        Link(Item.Id, *Counterpart);
    }
    for (const SyncItem& Item : To) {
        if (LinkedTo.contains(Item.Id)) {
            continue;
        }
        // One more lookup the other way before removing: the same song may be there under another id.
        if (const std::optional<std::string> Back1 = Back(Item); Back1 && !Back1->empty() && FromIndex.contains(*Back1)) {
            if (!LinkedFrom.contains(*Back1)) {
                Link(*Back1, Item.Id);
            }
            Plan.Notes.push_back(std::format("\"{}\" is on both sides under different versions; kept", Item.Title));
            continue;
        }
        Plan.Changes.push_back(bFromYtm ? Make(SyncOp::RemoveFromSpotify, Item.Id, {}, &Item) : Make(SyncOp::RemoveFromYtm, {}, Item.Id, &Item, Item.SetVideoId));
    }
    Order(Plan.Changes);
    return Plan;
}

SyncGuardVerdict CheckGuard(const SyncPlan& Plan, const std::size_t PairSize, const std::size_t BaselineSize, const bool bOneSideEmpty, const SyncGuardLimits& Limits) {
    const int Removals = Plan.Removals();
    if (Removals == 0) {
        return {};
    }
    if (bOneSideEmpty && BaselineSize > 0) {
        return {true, std::format("One side looks empty, so this sync would remove {} songs. Check that both accounts are signed in before confirming.", Removals)};
    }
    if (Removals > Limits.MaxRemovals) {
        return {true, std::format("This sync would remove {} songs (more than {}).", Removals, Limits.MaxRemovals)};
    }
    if (static_cast<int>(PairSize) >= Limits.MinSizeForShare && static_cast<double>(Removals) > Limits.MaxRemovalShare * static_cast<double>(PairSize)) {
        return {true, std::format("This sync would remove {} of {} songs (more than {}%).", Removals, PairSize, static_cast<int>(Limits.MaxRemovalShare * 100))};
    }
    return {};
}

std::vector<SyncChange> Inverse(const std::vector<SyncChange>& Applied) {
    std::vector<SyncChange> Out;
    for (auto It = Applied.rbegin(); It != Applied.rend(); ++It) {
        SyncChange C = *It;
        switch (C.Op) {
            case SyncOp::AddToYtm: C.Op = SyncOp::RemoveFromYtm; break;
            case SyncOp::RemoveFromYtm: C.Op = SyncOp::AddToYtm; break;
            case SyncOp::AddToSpotify: C.Op = SyncOp::RemoveFromSpotify; break;
            case SyncOp::RemoveFromSpotify: C.Op = SyncOp::AddToSpotify; break;
        }
        C.SetVideoId.clear(); // looked up again when undoing (a re-add gets a new entry id)
        Out.push_back(std::move(C));
    }
    return Out;
}

const char* OpName(const SyncOp Op) {
    switch (Op) {
        case SyncOp::AddToYtm: return "add_ytm";
        case SyncOp::RemoveFromYtm: return "remove_ytm";
        case SyncOp::AddToSpotify: return "add_spotify";
        case SyncOp::RemoveFromSpotify: return "remove_spotify";
    }
    return "add_ytm";
}

nlohmann::json ToJson(const SyncChange& C) {
    return {{"op", OpName(C.Op)}, {"spotify_id", C.SpotifyId}, {"video_id", C.VideoId}, {"set_video_id", C.SetVideoId}, {"title", C.Title}, {"artists", C.Artists}};
}

std::optional<SyncChange> ChangeFromJson(const nlohmann::json& J) {
    if (!J.is_object()) {
        return std::nullopt;
    }
    const auto Str = [&J](const char* Name, const std::size_t Max) {
        const auto It = J.find(Name);
        return It != J.end() && It->is_string() ? CleanText(It->get<std::string>(), Max) : std::string();
    };
    SyncChange C;
    const std::string Op = Str("op", 16);
    bool bKnown = false;
    for (const SyncOp Candidate : {SyncOp::AddToYtm, SyncOp::RemoveFromYtm, SyncOp::AddToSpotify, SyncOp::RemoveFromSpotify}) {
        if (Op == OpName(Candidate)) {
            C.Op = Candidate;
            bKnown = true;
        }
    }
    C.SpotifyId = Str("spotify_id", 22);
    C.VideoId = Str("video_id", 11);
    C.SetVideoId = Str("set_video_id", 64);
    C.Title = Str("title", 300);
    C.Artists = Str("artists", 300);
    if (!bKnown || (!C.SpotifyId.empty() && !IsValidSpotifyId(C.SpotifyId)) || (!C.VideoId.empty() && !IsValidVideoId(C.VideoId))) {
        return std::nullopt;
    }
    return C;
}

} // namespace SyncPlanner
} // namespace unsignedhx
