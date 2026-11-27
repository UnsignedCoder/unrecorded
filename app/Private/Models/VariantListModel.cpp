#include "app/Public/Models/VariantListModel.h"

#include <QHash>
#include <QSet>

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

bool VariantListModel::ApplyRows(QList<QVariantMap> NewRows, const QString& IdKey, const int MaxSteps) {
    // Ids must exist and be unique on both sides, or matching rows means nothing.
    QStringList Target;
    QHash<QString, qsizetype> TargetIndex;
    for (const QVariantMap& Row : NewRows) {
        const QString Id = Row.value(IdKey).toString();
        if (Id.isEmpty() || TargetIndex.contains(Id)) {
            SetRows(std::move(NewRows));
            return false;
        }
        TargetIndex.insert(Id, Target.size());
        Target.push_back(Id);
    }
    QStringList Order;
    QSet<QString> OldIds;
    for (const QVariantMap& Row : Rows) {
        const QString Id = Row.value(IdKey).toString();
        if (Id.isEmpty() || OldIds.contains(Id)) {
            SetRows(std::move(NewRows));
            return false;
        }
        OldIds.insert(Id);
        Order.push_back(Id);
    }

    // Plan on ids only, then apply: so a big reshuffle can reset in one go instead.
    // 1. Removals (back to front, contiguous runs): [First, Last].
    QList<std::pair<qsizetype, qsizetype>> Removals;
    for (qsizetype I = Order.size() - 1; I >= 0;) {
        if (TargetIndex.contains(Order[I])) {
            --I;
            continue;
        }
        qsizetype First = I;
        while (First > 0 && !TargetIndex.contains(Order[First - 1])) {
            --First;
        }
        Removals.push_back({First, I});
        Order.remove(First, I - First + 1);
        I = First - 1;
    }
    // 2. Walk the new order. A row that only slid down (everything after it moved up one) is
    //    moved down in one step; otherwise the wanted row moves up, or is inserted.
    enum class Kind { MoveDown, MoveUp, Insert };
    struct Step {
        Kind Type;
        qsizetype From;
        qsizetype To;
    };
    QList<Step> Steps;
    for (qsizetype I = 0; I < Target.size();) {
        if (I < Order.size() && Order[I] == Target[I]) {
            ++I;
            continue;
        }
        if (Steps.size() >= MaxSteps) {
            SetRows(std::move(NewRows));
            return false;
        }
        if (I + 1 < Order.size() && Order[I + 1] == Target[I] && TargetIndex.value(Order[I]) > I) {
            // Before the first later row that belongs after it (or at the end).
            const qsizetype Wanted = TargetIndex.value(Order[I]);
            qsizetype To = Order.size() - 1;
            for (qsizetype J = I + 1; J < Order.size(); ++J) {
                if (TargetIndex.value(Order[J]) > Wanted) {
                    To = J - 1;
                    break;
                }
            }
            Steps.push_back({Kind::MoveDown, I, To});
            Order.move(I, To);
            continue; // re-check the same position
        }
        const qsizetype At = Order.indexOf(Target[I], I + 1);
        if (At >= 0) {
            Steps.push_back({Kind::MoveUp, At, I});
            Order.move(At, I);
        } else {
            Steps.push_back({Kind::Insert, I, I});
            Order.insert(I, Target[I]);
        }
        ++I;
    }

    const qsizetype OldCount = Rows.size();
    for (const auto& [First, Last] : Removals) {
        beginRemoveRows({}, static_cast<int>(First), static_cast<int>(Last));
        Rows.remove(First, Last - First + 1);
        endRemoveRows();
    }
    for (const Step& S : Steps) {
        switch (S.Type) {
            case Kind::MoveDown:
                // Qt's destination is in pre-move coordinates: one past the target slot.
                beginMoveRows({}, static_cast<int>(S.From), static_cast<int>(S.From), {}, static_cast<int>(S.To + 1));
                Rows.move(S.From, S.To);
                endMoveRows();
                break;
            case Kind::MoveUp:
                beginMoveRows({}, static_cast<int>(S.From), static_cast<int>(S.From), {}, static_cast<int>(S.To));
                Rows.move(S.From, S.To);
                endMoveRows();
                break;
            case Kind::Insert:
                beginInsertRows({}, static_cast<int>(S.From), static_cast<int>(S.From));
                Rows.insert(S.From, NewRows[S.From]);
                endInsertRows();
                break;
        }
    }
    // Same ids in the same order now: refresh rows whose content changed.
    for (qsizetype I = 0; I < Rows.size(); ++I) {
        if (Rows[I] != NewRows[I]) {
            Rows[I] = NewRows[I];
            emit dataChanged(index(static_cast<int>(I)), index(static_cast<int>(I)));
        }
    }
    if (Rows.size() != OldCount) {
        emit countChanged();
    }
    return true;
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
