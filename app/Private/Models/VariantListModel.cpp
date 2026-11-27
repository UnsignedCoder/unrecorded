#include "app/Public/Models/VariantListModel.h"

#include <QHash>
#include <QSet>

#include "engine/Public/Core/ListDiff.h"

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
    RowKeys.clear(); // unknown until the next keyed apply
    endResetModel();
    emit countChanged();
}

void VariantListModel::AppendRows(const QList<QVariantMap>& More) {
    if (More.isEmpty()) {
        return;
    }
    beginInsertRows({}, static_cast<int>(Rows.size()), static_cast<int>(Rows.size() + More.size() - 1));
    Rows.append(More);
    RowKeys.clear(); // AppendKeyedRows keeps keys; a plain append drops them
    endInsertRows();
    emit countChanged();
}

bool VariantListModel::ApplyRows(QList<QVariantMap> NewRows, const QString& IdKey, const int MaxSteps) {
    // Ids must exist and be unique on both sides here (a queue item id means one row).
    QStringList Keys;
    QSet<QString> Seen;
    for (const QVariantMap& Row : NewRows) {
        const QString Id = Row.value(IdKey).toString();
        if (Id.isEmpty() || Seen.contains(Id)) {
            SetRows(std::move(NewRows));
            return false;
        }
        Seen.insert(Id);
        Keys.push_back(Id);
    }
    Seen.clear();
    QStringList OldKeys;
    for (const QVariantMap& Row : Rows) {
        const QString Id = Row.value(IdKey).toString();
        if (Id.isEmpty() || Seen.contains(Id)) {
            SetRows(std::move(NewRows));
            return false;
        }
        Seen.insert(Id);
        OldKeys.push_back(Id);
    }
    RowKeys = std::move(OldKeys);
    return ApplyKeyedRows(std::move(NewRows), std::move(Keys), MaxSteps);
}

QStringList VariantListModel::KeysOf(const QList<QVariantMap>& Of, const KeyFn& Key) {
    QStringList Out;
    Out.reserve(Of.size());
    for (const QVariantMap& Row : Of) {
        Out.push_back(Key(Row));
    }
    return Out;
}

bool VariantListModel::ApplyKeyedRows(QList<QVariantMap> NewRows, QStringList NewKeys, const int MaxSteps) {
    if (NewKeys.size() != NewRows.size()) {
        SetRows(std::move(NewRows));
        return false;
    }
    if (RowKeys.size() != Rows.size()) {
        // Rows were set without keys (SetRows, a plain AppendRows): nothing to match them by.
        SetKeyedRows(std::move(NewRows), std::move(NewKeys));
        return false;
    }
    const std::vector<QString> Old(RowKeys.begin(), RowKeys.end());
    const std::vector<QString> New(NewKeys.begin(), NewKeys.end());
    const ListDiff::Plan Plan = ListDiff::Compute<QString>(std::span<const QString>(Old), std::span<const QString>(New), static_cast<std::size_t>(std::max(0, MaxSteps)));
    if (Plan.bTooMany) {
        SetRows(std::move(NewRows));
        RowKeys = std::move(NewKeys);
        return false;
    }
    const qsizetype OldCount = Rows.size();
    for (const ListDiff::Op& Step : Plan.Ops) {
        switch (Step.Type) {
            case ListDiff::Op::Kind::Remove:
                beginRemoveRows({}, Step.At, Step.At + Step.Count - 1);
                Rows.remove(Step.At, Step.Count);
                RowKeys.remove(Step.At, Step.Count);
                endRemoveRows();
                break;
            case ListDiff::Op::Kind::Move:
                // Qt's destination is in pre-move coordinates: one past the target slot when moving down.
                beginMoveRows({}, Step.At, Step.At, {}, Step.To > Step.At ? Step.To + 1 : Step.To);
                Rows.move(Step.At, Step.To);
                RowKeys.move(Step.At, Step.To);
                endMoveRows();
                break;
            case ListDiff::Op::Kind::Insert:
                beginInsertRows({}, Step.At, Step.At + Step.Count - 1);
                for (int I = 0; I < Step.Count; ++I) {
                    Rows.insert(Step.At + I, NewRows[Step.NewIndex + I]);
                    RowKeys.insert(Step.At + I, NewKeys[Step.NewIndex + I]);
                }
                endInsertRows();
                break;
        }
    }
    // Same rows in the same order now: refresh the ones whose content changed, in runs.
    for (qsizetype I = 0; I < Rows.size(); ++I) {
        if (Rows[I] == NewRows[I]) {
            continue;
        }
        qsizetype Last = I;
        Rows[I] = std::move(NewRows[I]);
        while (Last + 1 < Rows.size() && Rows[Last + 1] != NewRows[Last + 1]) {
            ++Last;
            Rows[Last] = std::move(NewRows[Last]);
        }
        emit dataChanged(index(static_cast<int>(I)), index(static_cast<int>(Last)));
        I = Last;
    }
    if (Rows.size() != OldCount) {
        emit countChanged();
    }
    return true;
}

void VariantListModel::SetKeyedRows(QList<QVariantMap> NewRows, QStringList NewKeys) {
    beginResetModel();
    Rows = std::move(NewRows);
    RowKeys = NewKeys.size() == Rows.size() ? std::move(NewKeys) : QStringList{};
    endResetModel();
    emit countChanged();
}

void VariantListModel::AppendKeyedRows(const QList<QVariantMap>& More, const QStringList& MoreKeys) {
    if (More.isEmpty()) {
        return;
    }
    const bool bKeyed = RowKeys.size() == Rows.size() && MoreKeys.size() == More.size();
    beginInsertRows({}, static_cast<int>(Rows.size()), static_cast<int>(Rows.size() + More.size() - 1));
    Rows.append(More);
    if (bKeyed) {
        RowKeys.append(MoreKeys);
    } else {
        RowKeys.clear();
    }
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
