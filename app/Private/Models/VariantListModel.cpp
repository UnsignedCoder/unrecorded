#include "app/Public/Models/VariantListModel.h"

namespace unsignedhx {

VariantListModel::VariantListModel(QStringList InRoleKeys, QObject* Parent) : QAbstractListModel(Parent), RoleKeys(std::move(InRoleKeys)) {}

int VariantListModel::rowCount(const QModelIndex& Parent) const {
    return Parent.isValid() ? 0 : static_cast<int>(Rows.size());
}

QVariant VariantListModel::data(const QModelIndex& Index, const int Role) const {
    const int Key = Role - Qt::UserRole - 1;
    if (!Index.isValid() || Index.row() >= Rows.size() || Key < 0 || Key >= RoleKeys.size()) {
        return {};
    }
    return Rows[Index.row()].value(RoleKeys[Key]);
}

QHash<int, QByteArray> VariantListModel::roleNames() const {
    QHash<int, QByteArray> Names;
    for (int I = 0; I < RoleKeys.size(); ++I) {
        Names.insert(Qt::UserRole + 1 + I, RoleKeys[I].toUtf8());
    }
    return Names;
}

QVariantMap VariantListModel::get(const int Index) const {
    return Index >= 0 && Index < Rows.size() ? Rows[Index] : QVariantMap{};
}

QVariantList VariantListModel::rows() const {
    QVariantList Out;
    Out.reserve(Rows.size());
    for (const QVariantMap& Row : Rows) {
        Out.push_back(Row);
    }
    return Out;
}

void VariantListModel::SetRows(QList<QVariantMap> NewRows) {
    beginResetModel();
    Rows = std::move(NewRows);
    endResetModel();
    emit countChanged();
}

void VariantListModel::AppendRows(const QList<QVariantMap>& More) {
    if (More.isEmpty()) {
        return;
    }
    beginInsertRows({}, static_cast<int>(Rows.size()), static_cast<int>(Rows.size() + More.size() - 1));
    Rows.append(More);
    endInsertRows();
    emit countChanged();
}

void VariantListModel::SetRow(const int Index, QVariantMap Row) {
    if (Index < 0 || Index >= Rows.size()) {
        return;
    }
    Rows[Index] = std::move(Row);
    const QModelIndex Changed = index(Index);
    emit dataChanged(Changed, Changed);
}

} // namespace unsignedhx
