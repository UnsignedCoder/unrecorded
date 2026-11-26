#pragma once
#include <cstdint>
#include <string>

namespace unsignedhx::tests {
    /** @brief This process's media session as Windows sees it (consumer side). */
    struct SmtcProbeResult {
        /** Title. */
        std::wstring Title;
        /** Artist. */
        std::wstring Artist;
        /** Album. */
        std::wstring Album;
        /** Artwork was set. */
        bool bHasThumbnail = false;
        /** GlobalSystemMediaTransportControlsSessionPlaybackStatus (Closed 0, Opened 1, Changing 2, Stopped 3, Playing 4, Paused 5). */
        int Status = -1;
        /** Timeline position and end in ms. */
        std::int64_t PositionMs = 0;
        std::int64_t EndMs = 0;
    };

    /**
     * @brief Finds this executable's session in GlobalSystemMediaTransportControlsSessionManager.
     * @return False if there is none (or the API failed).
     */
    bool ProbeOwnSmtcSession(SmtcProbeResult& Out);
} // namespace unsignedhx::tests
