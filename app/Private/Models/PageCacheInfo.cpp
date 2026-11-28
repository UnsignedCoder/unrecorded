#include "app/Public/Models/PageCacheInfo.h"

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/ArtistPageModel.h"
#include "app/Public/Models/CollectionStore.h"
#include "app/Public/Models/PageModels.h"
#include "engine/Public/Library/LibraryCache.h"

namespace unsignedhx {

PageCacheInfo::PageCacheInfo(QObject* Parent) : QObject(Parent) {}

bool PageCacheInfo::isCached(const QString& Page, const QVariantMap& Props) const {
    if (Page == QStringLiteral("home")) {
        return ShelfPageModel::HasCached(QStringLiteral("FEmusic_home"), {});
    }
    if (Page == QStringLiteral("explore")) {
        return ShelfPageModel::HasCached(QStringLiteral("FEmusic_explore"), {});
    }
    if (Page == QStringLiteral("browse")) {
        return ShelfPageModel::HasCached(Props.value("browseId").toString(), Props.value("browseParams").toString());
    }
    if (Page == QStringLiteral("charts")) {
        return ShelfPageModel::HasCached(QStringLiteral("FEmusic_charts"), Props.value("country").toString());
    }
    if (Page == QStringLiteral("library")) {
        return true; // the synced library is local
    }
    if (Page == QStringLiteral("playlist") || Page == QStringLiteral("album")) {
        const QString Id = Page == QStringLiteral("album") ? Props.value("browseId").toString() : Props.value("playlistId").toString();
        const QString Kind = Page == QStringLiteral("playlist") && Id == QStringLiteral("LM") ? QStringLiteral("liked") : Page;
        if (Id.isEmpty()) {
            return false;
        }
        if (const CollectionStore::Entry* E = CollectionStore::Instance().Find(CollectionStore::KeyOf(Kind, Id)); E && !E->Tracks.empty()) {
            return true;
        }
        Engine* Eng = AppContext::GetEngine();
        if (Page == QStringLiteral("playlist")) {
            const std::shared_ptr<const LibrarySnapshot> Library = Eng ? Eng->GetLibrary() : nullptr;
            const Playlist* P = Library ? Library->FindPlaylist(S(Id)) : nullptr;
            return P && !P->Tracks.empty();
        }
        const std::optional<CachedAlbum> Album = Eng ? Eng->GetCachedAlbum(S(Id)) : std::nullopt; // v19, ADR-0211
        return Album && !Album->Value.Tracks.empty();
    }
    if (Page == QStringLiteral("artist")) {
        return ArtistPageModel::HasCached(Props.value("channelId").toString());
    }
    return false;
}

} // namespace unsignedhx
