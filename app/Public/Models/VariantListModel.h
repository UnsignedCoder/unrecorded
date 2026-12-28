#pragma once
#include <functional>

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
        /**
         * @brief Replaces every row with the smallest set of removes, moves and inserts, matching
         *        rows by IdKey (ADR-0153), so views animate what actually changed (a reordered
         *        queue row moves, a removed one leaves, the rest slide) instead of rebuilding
         *        every delegate. Rows whose content changed get dataChanged.
         *
         * Forwards to ApplyKeyedRows (ADR-0180): falls back to one reset when ids are missing or
         * repeated, or when the change would take more than MaxSteps steps, counting each run of
         * removals and each run of insertions once, plus every move (a shuffle: a reset is
         * cheaper than 500 moves).
         * @param NewRows The new rows, in order.
         * @param IdKey The key that identifies a row across updates (e.g. "itemId").
         * @param MaxSteps Most moves plus inserts before a reset is used instead.
         * @return True if it was applied incrementally, false if it reset.
         */
        bool ApplyRows(QList<QVariantMap> NewRows, const QString& IdKey, int MaxSteps = 32);

        /** @brief Computes a row's diff key (ADR-0180). */
        using KeyFn = std::function<QString(const QVariantMap& Row)>;
        /** @brief The keys of Of, in order. */
        static QStringList KeysOf(const QList<QVariantMap>& Of, const KeyFn& Key);
        /**
         * @brief Like ApplyRows, but with keys given per row, and keys may repeat (the k-th old
         *        occurrence matches the k-th new one: the same video twice in a playlist). The
         *        plan is ListDiff::Compute (ADR-0180); rows whose content changed get dataChanged.
         * @param NewRows The new rows, in order.
         * @param NewKeys One key per new row.
         * @param MaxSteps Most removal runs, moves and insertion runs before a reset is used instead.
         * @return True if applied incrementally, false if it reset.
         */
        bool ApplyKeyedRows(QList<QVariantMap> NewRows, QStringList NewKeys, int MaxSteps = 64);
        /** @brief SetRows that remembers each row's key for the next ApplyKeyedRows. */
        void SetKeyedRows(QList<QVariantMap> NewRows, QStringList NewKeys);
        /** @brief AppendRows that keeps the keys (continuations of a keyed model). */
        void AppendKeyedRows(const QList<QVariantMap>& More, const QStringList& MoreKeys);

    signals:
        void countChanged();

    protected:
        QStringList RoleKeys;
        QList<QVariantMap> Rows;
        /** Diff key of each row, kept in step with Rows by the keyed calls (empty when unknown). */
        QStringList RowKeys;
    };
} // namespace unsignedhx
