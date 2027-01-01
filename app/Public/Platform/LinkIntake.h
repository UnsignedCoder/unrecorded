#pragma once
#include <QString>
#include <QVariantMap>

namespace unsignedhx {
    /**
     * @brief Turns a link or shared text that arrived from outside the app (an Android VIEW or
     *        SEND intent, ROADMAP 14.2.4) into one action for the UI (ADR-0320).
     *
     * Everything here is untrusted: the text comes from any app on the phone. LinkRouter does
     * the strict parse; this class only picks what to parse and what the UI does with it:
     * - **View** (`unrecorded://...` from a browser or another app): the whole URI goes to
     *   LinkRouter::Parse.
     * - **Share** (`ACTION_SEND text/plain`: "Check out ... https://music.youtube.com/watch?v=...",
     *   a QR scan, the YouTube app): the first whitespace-separated token that looks like one of
     *   our links (LinkRouter::LooksLikeLink, after trimming the punctuation text puts around a
     *   link) goes to LinkRouter::Parse. Only the first such token counts, and a token that looks
     *   like our link but fails the parse is refused, not searched. Text with no link becomes a
     *   search suggestion: one line, control and format characters removed, at most
     *   MaxSearchLength characters.
     *
     * The action is a QVariantMap with `kind`:
     * - `route`: open a page (`page`, `props`): playlists, albums, artists and browse pages. Only
     *   opens something to look at.
     * - `play`: `videoId` (and `playlistId`): the UI asks first ("Play this song?").
     * - `jam`: `joinToken`: the UI shows the join sheet with the link filled in; joining is the
     *   user's tap (ADR-0076).
     * - `search`: `text`: the UI offers to search for it; nothing is sent until the user taps.
     * - `refused`: `reason` (safe to log; never the link).
     *
     * @note Pure and thread-safe: no state, no I/O. Desktop-tested (LinkIntakeTests) and run over
     *       the link corpus in tests/fuzz/corpus/links.
     */
    class LinkIntake {
    public:
        /** Where the text came from. */
        enum class Source {
            /** ACTION_VIEW: the intent's data URI. */
            View,
            /** ACTION_SEND text/plain: EXTRA_TEXT. */
            Share,
        };

        /** Longest shared text read; the rest is ignored (Kotlin also caps what it passes). */
        static constexpr qsizetype MaxSharedText = 8192;
        /** Longest search suggestion made from shared text. */
        static constexpr qsizetype MaxSearchLength = 200;

        /**
         * @brief The first token in shared text that looks like one of our links.
         * @param Text Untrusted shared text.
         * @return The token with surrounding punctuation trimmed, or empty if there is none.
         */
        static QString ExtractSharedLink(const QString& Text);

        /**
         * @brief Shared text as a search suggestion: whitespace runs become one space, control
         *        and format characters (bidi overrides, zero-width) are dropped, capped at
         *        MaxSearchLength (not splitting a surrogate pair).
         * @return The suggestion, or empty if nothing printable is left.
         */
        static QString SearchSuggestion(const QString& Text);

        /**
         * @brief The action for a link or shared text (see the class comment).
         * @param From View or Share.
         * @param Text The untrusted text.
         */
        static QVariantMap Decide(Source From, const QString& Text);

        /** @brief "view" / "share" to a Source; false for anything else. */
        static bool SourceFromName(const QString& Name, Source& Out);
    };
} // namespace unsignedhx
