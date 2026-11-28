#include "engine/Public/Cache/ArtworkIdentity.h"

#include <cctype>
#include <unordered_map>

namespace unsignedhx {

namespace {
    /** The parts of an absolute URL the rule looks at (views into the original string). */
    struct UrlParts {
        /** "https". */
        std::string_view Scheme;
        /** "i.ytimg.com". */
        std::string_view Host;
        /** "/vi/x/hq.jpg" (no query, no fragment; empty when there is none). */
        std::string_view Path;
    };

    /** Splits "scheme://host/path?query#fragment"; false for anything without a host or with userinfo. */
    bool Split(const std::string_view Url, UrlParts& Out) {
        const std::size_t SchemeEnd = Url.find("://");
        if (SchemeEnd == std::string_view::npos || SchemeEnd == 0) {
            return false;
        }
        Out.Scheme = Url.substr(0, SchemeEnd);
        const std::string_view Rest = Url.substr(SchemeEnd + 3);
        const std::size_t HostEnd = Rest.find_first_of("/?#");
        Out.Host = Rest.substr(0, HostEnd);
        if (Out.Host.empty() || Out.Host.find('@') != std::string_view::npos) {
            return false; // userinfo tricks never match anything
        }
        if (HostEnd == std::string_view::npos || Rest[HostEnd] != '/') {
            Out.Path = {};
            return true;
        }
        const std::string_view AfterHost = Rest.substr(HostEnd);
        Out.Path = AfterHost.substr(0, AfterHost.find_first_of("?#"));
        return true;
    }

    bool EqualsIgnoringCase(const std::string_view A, const std::string_view B) {
        if (A.size() != B.size()) {
            return false;
        }
        for (std::size_t I = 0; I < A.size(); ++I) {
            if (std::tolower(static_cast<unsigned char>(A[I])) != std::tolower(static_cast<unsigned char>(B[I]))) {
                return false;
            }
        }
        return true;
    }

    /** Host is Root or a subdomain of it (case-insensitive). */
    bool IsOrUnder(const std::string_view Host, const std::string_view Root) {
        if (Host.size() == Root.size()) {
            return EqualsIgnoringCase(Host, Root);
        }
        return Host.size() > Root.size() && Host[Host.size() - Root.size() - 1] == '.' && EqualsIgnoringCase(Host.substr(Host.size() - Root.size()), Root);
    }

    bool AllDigits(const std::string_view Text) {
        if (Text.empty()) {
            return false;
        }
        for (const char C : Text) {
            if (C < '0' || C > '9') {
                return false;
            }
        }
        return true;
    }

    /**
     * Google image paths end in "=<options>", dash-separated ("w544-h544-l90-rj", "s176-c-k-c0x00ffffff-no-rj").
     * Returns the path with the size options (wN, hN, sN) dropped; what is left must match.
     */
    std::string WithoutSizeOptions(const std::string_view Path) {
        const std::size_t Slash = Path.rfind('/');
        const std::size_t Equals = Path.rfind('=');
        if (Equals == std::string_view::npos || (Slash != std::string_view::npos && Equals < Slash)) {
            return std::string(Path);
        }
        std::string Out(Path.substr(0, Equals + 1));
        std::string_view Options = Path.substr(Equals + 1);
        bool bFirst = true;
        while (!Options.empty()) {
            const std::size_t Dash = Options.find('-');
            const std::string_view Option = Options.substr(0, Dash);
            Options = Dash == std::string_view::npos ? std::string_view() : Options.substr(Dash + 1);
            const bool bSize = Option.size() > 1 && (Option[0] == 'w' || Option[0] == 'h' || Option[0] == 's') && AllDigits(Option.substr(1));
            if (bSize) {
                continue;
            }
            if (!bFirst) {
                Out += '-';
            }
            Out += Option;
            bFirst = false;
        }
        return Out;
    }

    /** What identifies a card on a page: its kind and its target (as the app's ItemKey does). */
    std::string CardKey(const Card& C) {
        const std::string& Target = !C.BrowseId.empty() ? C.BrowseId : !C.PlaylistId.empty() ? C.PlaylistId : C.VideoId;
        if (Target.empty()) {
            return {};
        }
        return std::to_string(static_cast<int>(C.Kind)) + ':' + Target + ':' + C.BrowseParams;
    }

    /** Every artwork URL shown on a set of shelves, by item. */
    struct ShownArt {
        /** Card key (CardKey) to its shown URL. */
        std::unordered_map<std::string, std::string> Cards;
        /** Video id to its shown URL. */
        std::unordered_map<std::string, std::string> Tracks;

        /** Records every card and track of Shelves. */
        void Add(const std::vector<Shelf>& Shelves) {
            for (const Shelf& S : Shelves) {
                for (const Card& C : S.Cards) {
                    if (std::string Key = CardKey(C); !Key.empty() && !C.ThumbnailUrl.empty()) {
                        Cards.emplace(std::move(Key), C.ThumbnailUrl);
                    }
                }
                Add(S.Tracks);
            }
        }
        /** Records every track of List. */
        void Add(const std::vector<Track>& List) {
            for (const Track& T : List) {
                if (!T.VideoId.empty() && !T.ThumbnailUrl.empty()) {
                    Tracks.emplace(T.VideoId, T.ThumbnailUrl);
                }
            }
        }
        /** Gives the cards and tracks of Shelves their recorded URL where it is the same picture. */
        void Apply(std::vector<Shelf>& Shelves, const ArtworkIdentity::UsableFn& Usable) const {
            for (Shelf& S : Shelves) {
                for (Card& C : S.Cards) {
                    if (const auto It = Cards.find(CardKey(C)); It != Cards.end()) {
                        ArtworkIdentity::KeepShown(It->second, C.ThumbnailUrl, Usable);
                    }
                }
                Apply(S.Tracks, Usable);
            }
        }
        /** The same for a list of tracks. */
        void Apply(std::vector<Track>& List, const ArtworkIdentity::UsableFn& Usable) const {
            for (Track& T : List) {
                if (const auto It = Tracks.find(T.VideoId); It != Tracks.end()) {
                    ArtworkIdentity::KeepShown(It->second, T.ThumbnailUrl, Usable);
                }
            }
        }
    };
} // namespace

bool ArtworkIdentity::Same(const std::string_view A, const std::string_view B) {
    if (A == B) {
        return true;
    }
    UrlParts Left, Right;
    if (!Split(A, Left) || !Split(B, Right) || Left.Path.empty() || !EqualsIgnoringCase(Left.Scheme, Right.Scheme) || !EqualsIgnoringCase(Left.Host, Right.Host)) {
        return false;
    }
    if (IsOrUnder(Left.Host, "ytimg.com")) {
        return Left.Path == Right.Path; // the query is the per-fetch signature (sqp, rs)
    }
    if (IsOrUnder(Left.Host, "googleusercontent.com") || IsOrUnder(Left.Host, "ggpht.com")) {
        return WithoutSizeOptions(Left.Path) == WithoutSizeOptions(Right.Path);
    }
    return false; // elsewhere the query can be the picture
}

bool ArtworkIdentity::IsSigned(const std::string_view Url) {
    UrlParts Parts;
    return Split(Url, Parts) && IsOrUnder(Parts.Host, "ytimg.com");
}

bool ArtworkIdentity::KeepShown(const std::string& Shown, std::string& Fresh, const UsableFn& Usable) {
    if (Shown.empty() || Fresh == Shown || !Same(Shown, Fresh) || (Usable && !Usable(Shown))) {
        return false;
    }
    Fresh = Shown;
    return true;
}

void ArtworkIdentity::KeepShown(const std::vector<Track>& Shown, std::vector<Track>& Fresh, const UsableFn& Usable) {
    ShownArt Art;
    Art.Add(Shown);
    Art.Apply(Fresh, Usable);
}

void ArtworkIdentity::KeepShown(const ShelfPage& Shown, ShelfPage& Fresh, const UsableFn& Usable) {
    ShownArt Art;
    Art.Add(Shown.Shelves);
    Art.Apply(Fresh.Shelves, Usable);
}

void ArtworkIdentity::KeepShown(const Album& Shown, Album& Fresh, const UsableFn& Usable) {
    KeepShown(Shown.ThumbnailUrl, Fresh.ThumbnailUrl, Usable);
    ShownArt Art;
    Art.Add(Shown.Tracks);
    Art.Add(Shown.MoreShelves);
    Art.Apply(Fresh.Tracks, Usable);
    Art.Apply(Fresh.MoreShelves, Usable);
}

void ArtworkIdentity::KeepShown(const Artist& Shown, Artist& Fresh, const UsableFn& Usable) {
    KeepShown(Shown.ThumbnailUrl, Fresh.ThumbnailUrl, Usable);
    ShownArt Art;
    Art.Add(Shown.Shelves);
    Art.Apply(Fresh.Shelves, Usable);
}

} // namespace unsignedhx
