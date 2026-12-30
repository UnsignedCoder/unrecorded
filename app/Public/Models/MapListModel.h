#pragma once
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"

namespace unsignedhx {
    /**
     * @brief A VariantListModel whose rows are set and edited from QML (14.6.3, ADR-0305).
     *
     * Two uses:
     * - a plain JS list shown through the same delegates as the page models (the phone's
     *   Downloads view turns `Actions.downloads` into rows with `model.title`, `model.bytes`);
     * - fixtures for `ytm-mobile-preview` and the QML tests: a QML component derived from it
     *   mimics a page model (CollectionPageModel, LibraryModel, ArtistPageModel, ShelfPageModel)
     *   with made-up rows, so the phone pages run with no engine and no network while the app
     *   reads the real models.
     *
     * Roles are a fixed superset of the track, card, shelf and library keys (rows may omit any
     * of them: a missing key reads as undefined), so a view can attach before the rows arrive.
     * Every edit is a proper insert, remove or move, so views animate it like a real model.
     */
    class MapListModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT

    public:
        explicit MapListModel(QObject* Parent = nullptr);

        /** @brief The role keys every MapListModel has (tracks, cards, shelves, library rows, downloads). */
        static QStringList RoleKeysForMaps();

        /** @brief Replaces every row (one reset). Items that are not maps become empty rows. */
        Q_INVOKABLE void setRows(const QVariantList& Items);
        /** @brief Inserts Row at Index (clamped to 0..count). */
        Q_INVOKABLE void insertRow(int Index, const QVariantMap& Row);
        /** @brief Removes the row at Index. @return False if Index is out of range. */
        Q_INVOKABLE bool removeRowAt(int Index);
        /**
         * @brief Moves the row at From so it ends up at To (both are indexes before the move,
         *        like CollectionPageModel::move). @return False if either is out of range.
         */
        Q_INVOKABLE bool moveRow(int From, int To);
        /** @brief Replaces the row at Index in place (dataChanged). @return False if out of range. */
        Q_INVOKABLE bool replaceRow(int Index, const QVariantMap& Row);
    };
} // namespace unsignedhx
