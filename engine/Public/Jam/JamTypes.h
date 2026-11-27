#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace unsignedhx {
    /**
     * @brief A track as the Jam protocol carries it (`common.schema.json#/definitions/Track`).
     *
     * Everything here came from another participant through the server: plain text, already
     * cleaned by the server, re-validated by the client's schema check. Render as plain text.
     */
    struct JamTrack {
        /** 11-character YouTube video id. */
        std::string VideoId;
        /** Title (1 to 200 characters). */
        std::string Title;
        /** Artist line (may be empty). */
        std::string Artist;
        /** Album (may be empty). */
        std::string Album;
        /** Length in ms (0 = unknown). */
        std::int64_t DurationMs = 0;
        /** https thumbnail on an allowlisted image host, or empty. */
        std::string ThumbnailUrl;
    };

    /** @brief One entry of the room queue (or the item now playing). */
    struct JamQueueItem {
        /** Server-assigned id ("q12"). */
        std::string ItemId;
        /** The track. */
        JamTrack Track;
        /** Participant id of whoever added it ("added by"). */
        std::string AddedBy;
        /** Server time it was added. */
        std::int64_t AddedAtMs = 0;
    };

    /**
     * @brief A participant as the room sees them. Name, avatar and channel id are
     *        **self-asserted claims** (ADR-0063): show them as such, never as a verified account.
     */
    struct JamParticipant {
        /** Stable per room and key. */
        std::string ParticipantId;
        /** Claimed display name. */
        std::string DisplayName;
        /** Claimed avatar (allowlisted https image host) or empty. */
        std::string AvatarUrl;
        /** Claimed channel id ("UC" + 22) or empty. */
        std::string ChannelId;
        /** Server time of the first join of this key. */
        std::int64_t JoinedAtMs = 0;
    };

    /** @brief Room playback status. */
    enum class JamPlaybackStatus : std::uint8_t {
        Stopped,
        Playing,
        Paused,
    };

    /**
     * @brief Where the room's playback is (`Playback`). While playing, the position at server
     *        time t is `PosMs + (t - AtServerMs)`; an AtServerMs in the future is a scheduled start.
     */
    struct JamPlayback {
        /** Playing, paused or stopped. */
        JamPlaybackStatus Status = JamPlaybackStatus::Stopped;
        /** The item it refers to (empty when stopped). */
        std::string ItemId;
        /** Position at AtServerMs. */
        std::int64_t PosMs = 0;
        /** Server time the position refers to (or the scheduled start). */
        std::int64_t AtServerMs = 0;

        /**
         * @brief The expected position at server time Now (clamped at 0 and, if known, the duration).
         * @param NowServerMs Server time.
         * @param DurationMs Track length, 0 = unknown (no upper clamp).
         */
        std::int64_t PositionAt(std::int64_t NowServerMs, std::int64_t DurationMs = 0) const;
    };

    /** @brief One chat line. Text is PLAIN TEXT (never rich text, never a link target). */
    struct JamChatMessage {
        /** Server id ("m7"). */
        std::string MessageId;
        /** Sender. */
        std::string ParticipantId;
        /** Sender's claimed name at send time. */
        std::string DisplayName;
        /** The message (1 to 500 characters, cleaned by the server). */
        std::string Text;
        /** Server time sent. */
        std::int64_t SentAtMs = 0;
    };

    /** @brief One emoji's count in a reaction burst. */
    struct JamReaction {
        /** One of the 12 allowed emoji (UTF-8). */
        std::string Emoji;
        /** How many in the window. */
        int Count = 0;
        /** Up to 10 senders. */
        std::vector<std::string> From;
    };

    /** @brief The whole room (`RoomState`), as the last snapshot plus every delta since. */
    struct JamRoomState {
        /** Room id (not a secret). */
        std::string SessionId;
        /** Room name (may be empty). */
        std::string Name;
        /** Current host, empty when nobody holds the seat. */
        std::string HostId;
        /** Connected participants. */
        std::vector<JamParticipant> Participants;
        /** What is playing (also the item Playback refers to). */
        std::optional<JamQueueItem> NowPlaying;
        /** Upcoming items (at most 200). */
        std::vector<JamQueueItem> Queue;
        /** Playback state. */
        JamPlayback Playback;
        /** The last 50 chat messages, oldest first. */
        std::vector<JamChatMessage> RecentChat;
        /** Server time the room was created. */
        std::int64_t CreatedAtMs = 0;
    };

    /** @brief Server limits from `welcome` (Limits). */
    struct JamLimits {
        int QueueMax = 200;
        int ChatMaxChars = 500;
        int ParticipantsMax = 50;
        int ReactionBurst = 10;
        double ReactionPerSec = 3.0;
        int ChatBurst = 5;
        double ChatPerSec = 1.0;
        std::int64_t FailoverGraceMs = 5000;
        std::int64_t TransitionLeadMs = 750;
    };

    /** @brief The fixed reaction set (common.schema.json ReactionEmoji), UTF-8. */
    inline const std::vector<std::string>& JamReactionEmoji() {
        static const std::vector<std::string> Set = {"\xF0\x9F\x94\xA5", "\xE2\x9D\xA4\xEF\xB8\x8F", "\xF0\x9F\x98\x82", "\xF0\x9F\x91\x8F",
                                                     "\xF0\x9F\x8E\x89", "\xF0\x9F\x98\xAE", "\xF0\x9F\x98\xA2", "\xF0\x9F\x99\x8C",
                                                     "\xF0\x9F\x92\x83", "\xF0\x9F\xA4\x98", "\xF0\x9F\x91\x8D", "\xF0\x9F\x8E\xB6"};
        return Set;
    }
} // namespace unsignedhx
