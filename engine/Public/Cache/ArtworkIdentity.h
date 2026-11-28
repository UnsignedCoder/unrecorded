#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief When two artwork URLs show the same picture, and keeping the URL a cache already
     *        holds when a refresh brings the same picture under another one (ADR-0188, ADR-0213).
     *
     * YouTube re-signs i.ytimg.com thumbnails on every fetch (`?sqp=…&rs=…`), and Google's image
     * hosts (`*.googleusercontent.com`, `*.ggpht.com`) carry the size in a trailing option
     * (`=w544-h544-l90-rj`, `=s176-c-k-…`) that ThumbnailCache::SizedUrl rewrites per request
     * anyway. A refresh with the same content then has different URLs: the page compares
     * unequal, the picture is decoded again, and the disk thumbnail cache (keyed by the full URL)
     * misses and downloads it again. Keeping the URL already shown or stored makes an identical
     * refresh identical byte for byte, so nothing changes on screen, in memory or on disk.
     *
     * The rule is deliberately narrow: only known thumbnail hosts, same scheme and host, and the
     * same picture path. Anywhere else the query can be the picture
     * (`music.youtube.com/image/mixart?r=…`), so only equal strings are the same.
     *
     * @note Pure functions, any thread.
     */
    class ArtworkIdentity {
    public:
        /**
         * Whether a URL already shown or stored can still be used for its picture. Keeping a
         * signed i.ytimg.com URL in a disk cache is only safe while its picture is in the
         * thumbnail cache (its signature may expire); the engine passes that check.
         */
        using UsableFn = std::function<bool(const std::string& Url)>;

        /**
         * @brief True when A and B show the same picture: equal; or on `*.ytimg.com` the same
         *        host and path (the query is a per-fetch signature); or on `*.googleusercontent.com`
         *        and `*.ggpht.com` the same host and path once the size in the trailing `=` option
         *        is ignored (other options, such as a crop, must match).
         */
        static bool Same(std::string_view A, std::string_view B);
        /** @brief The URL is on `*.ytimg.com`, whose thumbnails carry a per-fetch signature. */
        static bool IsSigned(std::string_view Url);

        /**
         * @brief Gives every card and track of Fresh the artwork URL Shown had for the same item
         *        when it is the same picture (Same). Items match by kind and target (cards) or
         *        video id (tracks), wherever they are on the page.
         */
        static void KeepShown(const ShelfPage& Shown, ShelfPage& Fresh, const UsableFn& Usable = {});
        /** @brief The same for an album: its cover, its tracks and the cards under them. */
        static void KeepShown(const Album& Shown, Album& Fresh, const UsableFn& Usable = {});
        /** @brief The same for an artist: the header picture and every shelf. */
        static void KeepShown(const Artist& Shown, Artist& Fresh, const UsableFn& Usable = {});
        /** @brief The same for a list of tracks (by video id). */
        static void KeepShown(const std::vector<Track>& Shown, std::vector<Track>& Fresh, const UsableFn& Usable = {});
        /**
         * @brief Keeps Shown in Fresh when both name the same picture (and Usable, if given,
         *        accepts Shown). @return True if Fresh changed.
         */
        static bool KeepShown(const std::string& Shown, std::string& Fresh, const UsableFn& Usable = {});
    };
} // namespace unsignedhx
