#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/LinerNotes/LinerNotes.h"

namespace unsignedhx {

    class Engine;

    /**
     * @brief Liner Notes for QML (plan 13.8): one year's story cards from local stats.
     *
     * `cards` is a list of {kind, eyebrow, headline, body, items} with plain text only (the
     * engine built it from StatsService and cleaned every name). The page renders them with
     * `Text.PlainText`. narrate() asks the assistant for an optional paragraph (same consent and
     * caps as the assistant); it arrives as one more card of kind "narrative", inserted before
     * the outro, and is plain text too.
     *
     * @note GUI thread only. Show() is the test hook (no engine needed).
     */
    class LinerNotesModel : public QObject {
        Q_OBJECT
        QML_ELEMENT
        /** Year shown. */
        Q_PROPERTY(int year READ GetYear NOTIFY changed)
        /** "Your 2026 in music". */
        Q_PROPERTY(QString title READ GetTitle NOTIFY changed)
        /** The cards (plain text). */
        Q_PROPERTY(QVariantList cards READ GetCards NOTIFY changed)
        /** Nothing was played that year. */
        Q_PROPERTY(bool empty READ IsEmpty NOTIFY changed)
        /** Loading the stats. */
        Q_PROPERTY(bool loading READ IsLoading NOTIFY changed)
        /** Waiting for the AI narrative. */
        Q_PROPERTY(bool narrating READ IsNarrating NOTIFY changed)
        /** The last error (stats or narrative), plain text. */
        Q_PROPERTY(QString error READ GetError NOTIFY changed)

    public:
        explicit LinerNotesModel(QObject* Parent = nullptr);

        int GetYear() const { return Year; }
        QString GetTitle() const { return Title; }
        QVariantList GetCards() const { return Cards; }
        bool IsEmpty() const { return bEmpty; }
        bool IsLoading() const { return bLoading; }
        bool IsNarrating() const { return bNarrating; }
        QString GetError() const { return Error; }

        /** @brief Loads a year's story (0 = the current year). */
        Q_INVOKABLE void load(int InYear);
        /** @brief Asks the assistant for the optional narrative card. */
        Q_INVOKABLE void narrate();
        /** @brief The card as share text: "Headline · Eyebrow" (title and description for the share sheet). */
        Q_INVOKABLE QString shareTitle(int Index) const;

        /** @brief Shows a story directly (tests; also what load() ends with). */
        void Show(const LinerNotesStory& Story);
        /** @brief Inserts the narrative card (tests; also what narrate() ends with). */
        void ShowNarrative(const std::string& Text);

    signals:
        /** Any property changed. */
        void changed();

    private:
        /** Engine (null in QML tests). */
        Engine* EngineRef = nullptr;
        /** Year. */
        int Year = 0;
        /** Title. */
        QString Title;
        /** Cards. */
        QVariantList Cards;
        /** Empty year. */
        bool bEmpty = true;
        /** Loading flags. */
        bool bLoading = false;
        bool bNarrating = false;
        /** Last error. */
        QString Error;
        /** Drops stale loads when the year changes quickly. */
        int Generation = 0;
    };
} // namespace unsignedhx
