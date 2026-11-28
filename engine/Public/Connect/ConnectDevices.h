#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Connect/ConnectTypes.h"

namespace unsignedhx {
    /** @brief One other device of the group as we last heard from it. */
    struct ConnectRemoteDevice {
        /** Server-stamped device id. */
        std::string Id;
        /** Its last presence (absent until the first one arrives). */
        std::optional<ConnectPresence> Presence;
        /** Local steady time of that presence (ms). */
        double LastSeenLocalMs = 0.0;
        /** Local steady time it came online. */
        double OnlineSinceLocalMs = 0.0;
    };

    /** @brief Who plays: the winning claim among every device, us included. */
    struct ConnectAuthority {
        /** The device id that plays, or "" when nobody claims to. */
        std::string DeviceId;
        /** Its epoch. */
        std::uint64_t Epoch = 0;
    };

    /**
     * @brief The group's devices and the authority rule (CONNECT.md "Presence and authority"), pure.
     *
     * A device broadcasts presence every 5 s and on every change; one that hasn't for 15 s is gone
     * (PresenceTimeoutMs), and the server's `device_offline` removes one at once. The playing device
     * is the one with the highest (epoch, device id) among those claiming `active`; a device that sees
     * a higher claim than its own stops playing. Starting playback on a device claims
     * `max epoch seen + 1`, so the newest action wins and two devices never keep playing together.
     *
     * @note Not thread-safe: owned by the Connect thread.
     */
    class ConnectDeviceTable {
    public:
        /** A device that sent nothing for this long is gone. */
        static constexpr double PresenceTimeoutMs = 15'000.0;

        /** @brief The server says it is online (presence follows). */
        void OnOnline(const std::string& Id, double NowLocalMs);
        /** @brief A presence arrived. Returns true if anything a UI shows changed. */
        bool OnPresence(const std::string& Id, const ConnectPresence& Presence, double NowLocalMs);
        /** @brief The server says it left. Returns true if it was known. */
        bool OnOffline(const std::string& Id);
        /** @brief Drops devices silent for PresenceTimeoutMs. @return The ids dropped. */
        std::vector<std::string> Expire(double NowLocalMs);
        /** @brief Forgets everything (disconnected, new group). */
        void Clear() { Devices.clear(); }

        /**
         * @brief The authority among the others and us.
         * @param SelfId Our device id.
         * @param bSelfActive We claim active.
         * @param SelfEpoch Our epoch.
         */
        ConnectAuthority Resolve(const std::string& SelfId, bool bSelfActive, std::uint64_t SelfEpoch) const;
        /** @brief Highest epoch any device has claimed (active or not), so a new claim beats them all. */
        std::uint64_t MaxEpoch() const;

        /** @brief A device, or null. */
        const ConnectRemoteDevice* Find(const std::string& Id) const;
        /** @brief All devices, by id. */
        const std::map<std::string, ConnectRemoteDevice>& GetAll() const { return Devices; }

    private:
        /** By device id. */
        std::map<std::string, ConnectRemoteDevice> Devices;
    };
} // namespace unsignedhx
