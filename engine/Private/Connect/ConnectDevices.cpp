#include "engine/Public/Connect/ConnectDevices.h"

#include <algorithm>

namespace unsignedhx {

namespace {
    bool SameTrack(const std::optional<JamTrack>& A, const std::optional<JamTrack>& B) {
        if (A.has_value() != B.has_value()) {
            return false;
        }
        return !A || (A->VideoId == B->VideoId && A->Title == B->Title && A->Artist == B->Artist && A->ThumbnailUrl == B->ThumbnailUrl);
    }
} // namespace

void ConnectDeviceTable::OnOnline(const std::string& Id, const double NowLocalMs) {
    ConnectRemoteDevice& D = Devices[Id];
    D.Id = Id;
    D.LastSeenLocalMs = NowLocalMs;
    D.OnlineSinceLocalMs = NowLocalMs;
}

bool ConnectDeviceTable::OnPresence(const std::string& Id, const ConnectPresence& Presence, const double NowLocalMs) {
    ConnectRemoteDevice& D = Devices[Id];
    const bool bNew = !D.Presence.has_value();
    if (D.Id.empty()) {
        D.Id = Id;
        D.OnlineSinceLocalMs = NowLocalMs;
    }
    D.LastSeenLocalMs = NowLocalMs;
    bool bChanged = bNew;
    if (!bNew) {
        const ConnectPresence& Old = *D.Presence;
        bChanged = Old.Name != Presence.Name || Old.Type != Presence.Type || Old.bCanPlay != Presence.bCanPlay || Old.bActive != Presence.bActive
                   || Old.Epoch != Presence.Epoch || Old.State != Presence.State || !SameTrack(Old.Now, Presence.Now) || Old.Volume != Presence.Volume
                   || Old.bMuted != Presence.bMuted || Old.bShuffle != Presence.bShuffle || Old.Repeat != Presence.Repeat || Old.DurationMs != Presence.DurationMs
                   || Old.QueueLen != Presence.QueueLen || Old.PosMs != Presence.PosMs;
    }
    D.Presence = Presence;
    return bChanged;
}

bool ConnectDeviceTable::OnOffline(const std::string& Id) { return Devices.erase(Id) > 0; }

std::vector<std::string> ConnectDeviceTable::Expire(const double NowLocalMs) {
    std::vector<std::string> Gone;
    for (auto It = Devices.begin(); It != Devices.end();) {
        if (NowLocalMs - It->second.LastSeenLocalMs > PresenceTimeoutMs) {
            Gone.push_back(It->first);
            It = Devices.erase(It);
        } else {
            ++It;
        }
    }
    return Gone;
}

ConnectAuthority ConnectDeviceTable::Resolve(const std::string& SelfId, const bool bSelfActive, const std::uint64_t SelfEpoch) const {
    ConnectAuthority Best;
    bool bAny = false;
    const auto Consider = [&](const std::string& Id, const std::uint64_t Epoch) {
        if (!bAny || Epoch > Best.Epoch || (Epoch == Best.Epoch && Id > Best.DeviceId)) {
            Best = {.DeviceId = Id, .Epoch = Epoch};
            bAny = true;
        }
    };
    if (bSelfActive && !SelfId.empty()) {
        Consider(SelfId, SelfEpoch);
    }
    for (const auto& [Id, D] : Devices) {
        // A remote that can't play (the phone remote) never holds the authority, whatever it claims.
        if (D.Presence && D.Presence->bActive && D.Presence->bCanPlay) {
            Consider(Id, D.Presence->Epoch);
        }
    }
    return Best;
}

std::uint64_t ConnectDeviceTable::MaxEpoch() const {
    std::uint64_t Max = 0;
    for (const auto& [Id, D] : Devices) {
        if (D.Presence) {
            Max = std::max(Max, D.Presence->Epoch);
        }
    }
    return Max;
}

const ConnectRemoteDevice* ConnectDeviceTable::Find(const std::string& Id) const {
    const auto It = Devices.find(Id);
    return It == Devices.end() ? nullptr : &It->second;
}

} // namespace unsignedhx
