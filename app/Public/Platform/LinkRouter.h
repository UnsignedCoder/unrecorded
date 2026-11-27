#pragma once
#include <QString>
#include <QVariantMap>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Where a link points, after strict parsing (plan 9.5).
     *
     * Only the fields of the matching Kind are set. Every id has been checked against its
     * format (charset and length), so it can go straight into a route or an engine call.
     */
    struct LinkTarget {
        /** What the link asks for. */
        enum class Kind {
            /** Play a track (VideoId), optionally inside a playlist (PlaylistId). */
            Play,
            /** Open a playlist page (PlaylistId, without the "VL" browse prefix). */
            Playlist,
            /** Open an album page (BrowseId, "MPRE..."). */
            Album,
            /** Open an artist page (BrowseId, a "UC..." channel id). */
            Artist,
            /** Open a generic browse page (BrowseId). */
            Browse,
            /** Join a Jam (JamToken): opens the Jam page with the link filled in (10.7.1). */
            Jam,
        };

        /** The kind of target. */
        Kind Type = Kind::Browse;
        /** 11-character video id (Play). */
        QString VideoId;
        /** Playlist id (Playlist, or Play with a list= parameter). */
        QString PlaylistId;
        /** Browse id (Album, Artist, Browse). */
        QString BrowseId;
        /** 128-bit join token, base64url (22 chars) or hex (32 chars) (Jam). */
        QString JamToken;

        /** @brief The router page and props QML opens for this target ({page, props}); empty for Play and Jam. */
        QVariantMap ToRoute() const;
        /** @brief Stable name of the kind ("play", "playlist", ...), for logs and QML. */
        QString KindName() const;
    };

    /**
     * @brief Parses untrusted links from the clipboard, the command line and the
     *        `unrecorded://` protocol into a LinkTarget (plan 9.5).
     *
     * The input is never handed to a shell, a web view, or a file path: the only output is a
     * LinkTarget whose ids passed a strict format check. The rules:
     * - At most 2048 characters, no whitespace or control characters anywhere, no `\`.
     * - `https://` (or `http://`, upgraded) on exactly music.youtube.com, youtube.com,
     *   www.youtube.com, m.youtube.com or youtu.be. No user info, no port, no other host
     *   (so `music.youtube.com.evil.example` and `evil.example/music.youtube.com` fail).
     * - `unrecorded://` with the same paths as music.youtube.com (`unrecorded://watch?v=...`,
     *   `unrecorded://playlist?list=...`, `unrecorded://browse/...`, `unrecorded://channel/...`)
     *   plus `unrecorded://jam/<token>`.
     * - Paths: `/watch?v=` (with an optional `list=`), `/playlist?list=`, `/browse/<id>`,
     *   `/channel/<UC id>`, and on youtu.be `/<video id>`. Anything else is refused.
     * - Ids: video `[A-Za-z0-9_-]{11}`; playlist `[A-Za-z0-9_-]{2,80}`; browse ids start with
     *   a known prefix (MPRE, MPLA, MPAD, VL, UC, FE, MPSP) and use the same charset (at most 80).
     * - A duplicated query parameter (`v=a&v=b`) is refused rather than guessed.
     *
     * @note The roadmap called the protocol `ytmdesktop://`; the app is now Unrecorded, so it is
     *       `unrecorded://` (ADR-0048).
     * @see docs/PLATFORM_WINDOWS.md ("Links"), docs/SECURITY.md (M9 part 1)
     */
    class LinkRouter {
    public:
        /** The app's own URL scheme. */
        static constexpr const char* Scheme = "unrecorded";
        /** Longest link accepted. */
        static constexpr qsizetype MaxLinkLength = 2048;

        /**
         * @brief Parses a link.
         * @param Text The untrusted text (leading/trailing spaces from a paste are trimmed first).
         * @return The target, or InvalidArgument with a short reason (safe to log: no link text in it).
         */
        static Result<LinkTarget> Parse(const QString& Text);

        /** @brief True if Text looks like something Parse handles (a quick check for the search box). */
        static bool LooksLikeLink(const QString& Text);

        /** @brief True for an 11-character video id. */
        static bool IsVideoId(const QString& Id);
        /** @brief True for a playlist id (charset and length). */
        static bool IsPlaylistId(const QString& Id);
        /** @brief True for a browse id with an allowlisted prefix. */
        static bool IsBrowseId(const QString& Id);
        /** @brief True for a "UC" channel id (24 characters). */
        static bool IsChannelId(const QString& Id);
        /** @brief True for a Jam join token (22 base64url or 32 hex characters). */
        static bool IsJamToken(const QString& Token);
    };
} // namespace unsignedhx
