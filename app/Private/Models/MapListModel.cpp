#include "app/Public/Models/MapListModel.h"

#include <algorithm>

namespace unsignedhx {

MapListModel::MapListModel(QObject* Parent) : VariantListModel(RoleKeysForMaps(), Parent) {}

QStringList MapListModel::RoleKeysForMaps() {
    return {// Tracks (Convert::ToVariant(Track)) and collection rows
            QStringLiteral("videoId"), QStringLiteral("title"), QStringLiteral("artists"), QStringLiteral("artistsText"),
            QStringLiteral("albumId"), QStringLiteral("albumName"), QStringLiteral("duration"), QStringLiteral("durationLabel"),
            QStringLiteral("explicit"), QStringLiteral("thumbnail"), QStringLiteral("setVideoId"), QStringLiteral("like"),
            QStringLiteral("available"), QStringLiteral("playable"), QStringLiteral("sourceIndex"), QStringLiteral("downloaded"),
            // Cards and library rows
            QStringLiteral("kind"), QStringLiteral("subtitle"), QStringLiteral("browseId"), QStringLiteral("browseParams"),
            QStringLiteral("playlistId"), QStringLiteral("year"), QStringLiteral("trackCount"),
            // Shelves
            QStringLiteral("strapline"), QStringLiteral("moreBrowseId"), QStringLiteral("moreBrowseParams"), QStringLiteral("cards"),
            QStringLiteral("tracks"),
            // Downloads (Actions.downloads)
            QStringLiteral("bytes"),
            // Fixtures only: a placeholder colour where there is no artwork
            QStringLiteral("tint")};
}

void MapListModel::setRows(const QVariantList& Items) {
    QList<QVariantMap> NewRows;
    NewRows.reserve(Items.size());
    for (const QVariant& Item : Items) {
        NewRows.push_back(Item.toMap());
    }
    SetRows(std::move(NewRows));
}

void MapListModel::insertRow(const int Index, const QVariantMap& Row) {
    const int At = std::clamp(Index, 0, static_cast<int>(Rows.size()));
    beginInsertRows({}, At, At);
    Rows.insert(At, Row);
    RowKeys.clear();
    endInsertRows();
    emit countChanged();
}

bool MapListModel::removeRowAt(const int Index) {
    if (Index < 0 || Index >= Rows.size()) {
        return false;
    }
    beginRemoveRows({}, Index, Index);
    Rows.removeAt(Index);
    RowKeys.clear();
    endRemoveRows();
    emit countChanged();
    return true;
}

bool MapListModel::moveRow(const int From, const int To) {
    const int Count = static_cast<int>(Rows.size());
    if (From < 0 || From >= Count || To < 0 || To >= Count) {
        return false;
    }
    if (From == To) {
        return true;
    }
    // Qt's destination is the row the moved one goes before, counted before the move.
    if (!beginMoveRows({}, From, From, {}, To > From ? To + 1 : To)) {
        return false;
    }
    Rows.move(From, To);
    RowKeys.clear();
    endMoveRows();
    return true;
}

bool MapListModel::replaceRow(const int Index, const QVariantMap& Row) {
    if (Index < 0 || Index >= Rows.size()) {
        return false;
    }
    SetRow(Index, Row);
    return true;
}

} // namespace unsignedhx
