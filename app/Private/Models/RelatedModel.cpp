#include "app/Public/Models/RelatedModel.h"

#include "app/Public/Bridge/BridgeSupport.h"

namespace unsignedhx {

RelatedModel::RelatedModel(QObject* Parent) : VariantListModel({"title", "strapline", "moreBrowseId", "cards", "tracks"}, Parent) {
    if (Engine* E = AppContext::GetEngine()) {
        Loader = [E](const QString& Id, std::function<void(Result<ShelfPage>)> Done) { E->GetRelated(S(Id), std::move(Done)); };
    }
}

void RelatedModel::SetVideoId(const QString& Value) {
    if (Value == VideoId) {
        return;
    }
    VideoId = Value;
    Error.clear();
    if (LoadedFor != VideoId) {
        SetRows({}); // stale rows belong to the previous track
        LoadedFor.clear();
    }
    emit videoIdChanged();
    emit loadingChanged();
    MaybeLoad();
}

void RelatedModel::SetActive(const bool bValue) {
    if (bValue == bActive) {
        return;
    }
    bActive = bValue;
    emit activeChanged();
    MaybeLoad();
}

void RelatedModel::reload() {
    LoadedFor.clear();
    Error.clear();
    emit loadingChanged();
    MaybeLoad();
}

void RelatedModel::MaybeLoad() {
    if (!bActive || VideoId.isEmpty() || !Loader || LoadedFor == VideoId || !LoadingFor.isEmpty() || !Error.isEmpty()) {
        return;
    }
    LoadingFor = VideoId;
    bLoading = true;
    emit loadingChanged();
    Loader(VideoId, [this, Self = QPointer<QObject>(this), Id = VideoId](Result<ShelfPage> R) {
        PostToGui(Self, [this, Id, R = std::move(R)] {
            LoadingFor.clear();
            bLoading = false;
            if (Id != VideoId) {
                emit loadingChanged();
                MaybeLoad(); // the track changed while this was in flight: one request for the new one
                return;
            }
            if (!R) {
                Error = Q(R.error().Message);
                emit loadingChanged();
                return;
            }
            QList<QVariantMap> Rows;
            for (const Shelf& Row : R->Shelves) {
                Rows.push_back(Convert::ToVariant(Row));
            }
            LoadedFor = Id;
            SetRows(std::move(Rows));
            emit loadingChanged();
        });
    });
}

} // namespace unsignedhx
