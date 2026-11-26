#pragma once
#include <QAbstractListModel>
#include <QList>
#include <QStringList>
#include <QVariantMap>

namespace unsignedhx {
    /**
     * @brief A list model whose rows are maps; each key in RoleKeys is a QML role.
     *
     * Every page model (tracks, shelves, queue, library) is built on this, so QML delegates
     * and skins see one convention: `model.title`, `model.thumbnail`, ... with the same keys
     * as Convert::ToVariant. Rows can also be read whole with `get(i)`.
     */
    class VariantListModel : public QAbstractListModel {
        Q_OBJECT
        /** Number of rows. */
        Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

    public:
        explicit VariantListModel(QStringList InRoleKeys, QObject* Parent = nullptr);

        int rowCount(const QModelIndex& Parent = {}) const override;
        QVariant data(const QModelIndex& Index, int Role) const override;
        QHash<int, QByteArray> roleNames() const override;

        /** @brief Row Index as a map (empty if out of range). Virtual: a model may build rows on demand. */
        Q_INVOKABLE virtual QVariantMap get(int Index) const;
        /** @brief All rows. */
        Q_INVOKABLE virtual QVariantList rows() const;

        /** @brief Replaces every row (one reset). */
        void SetRows(QList<QVariantMap> NewRows);
        /** @brief Appends rows (continuations). */
        void AppendRows(const QList<QVariantMap>& More);
        /** @brief Replaces one row in place (e.g. like status changed). */
        void SetRow(int Index, QVariantMap Row);

    signals:
        void countChanged();

    protected:
        QStringList RoleKeys;
        QList<QVariantMap> Rows;
    };
} // namespace unsignedhx
