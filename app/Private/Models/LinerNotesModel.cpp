#include "app/Public/Models/LinerNotesModel.h"

#include <QDate>
#include <QPointer>
#include <QVariantMap>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"

namespace unsignedhx {

namespace {
    QVariantMap CardMap(const LinerNotesCard& C) {
        QStringList Items;
        for (const std::string& I : C.Items) {
            Items << Q(I);
        }
        return QVariantMap{{"kind", Q(C.Kind)}, {"eyebrow", Q(C.Eyebrow)}, {"headline", Q(C.Headline)}, {"body", Q(C.Body)}, {"items", Items}};
    }
} // namespace

LinerNotesModel::LinerNotesModel(QObject* Parent) : QObject(Parent), EngineRef(AppContext::GetEngine()) {}

void LinerNotesModel::Show(const LinerNotesStory& Story) {
    Year = Story.Year;
    Title = Q(Story.Title);
    bEmpty = Story.bEmpty;
    Cards.clear();
    for (const LinerNotesCard& C : Story.Cards) {
        Cards.push_back(CardMap(C));
    }
    emit changed();
}

void LinerNotesModel::ShowNarrative(const std::string& Text) {
    if (Text.empty()) {
        return;
    }
    const QVariantMap Card = CardMap(LinerNotesCard{"narrative", "In a few words", "", Text, {}});
    // Replace an earlier narrative; otherwise insert before the outro.
    for (qsizetype I = 0; I < Cards.size(); ++I) {
        if (Cards[I].toMap().value("kind") == QLatin1String("narrative")) {
            Cards[I] = Card;
            emit changed();
            return;
        }
    }
    const qsizetype At = (!Cards.isEmpty() && Cards.back().toMap().value("kind") == QLatin1String("outro")) ? Cards.size() - 1 : Cards.size();
    Cards.insert(At, Card);
    emit changed();
}

void LinerNotesModel::load(const int InYear) {
    const int Target = InYear > 0 ? InYear : QDate::currentDate().year();
    Year = Target;
    Error.clear();
    if (!EngineRef) {
        Error = tr("Liner Notes aren't available");
        emit changed();
        return;
    }
    bLoading = true;
    emit changed();
    const int ThisLoad = ++Generation;
    EngineRef->GetLinerNotes(Target, [this, Self = QPointer<QObject>(this), ThisLoad](Result<LinerNotesStory> R) {
        PostToGui(Self, [this, ThisLoad, R = std::move(R)] {
            if (ThisLoad != Generation) {
                return;
            }
            bLoading = false;
            if (R) {
                Show(*R);
            } else {
                Error = Q(R.error().Message);
                emit changed();
            }
        });
    });
}

void LinerNotesModel::narrate() {
    if (!EngineRef || bNarrating || bEmpty) {
        return;
    }
    bNarrating = true;
    Error.clear();
    emit changed();
    const int ThisLoad = Generation;
    EngineRef->NarrateLinerNotes(Year, [this, Self = QPointer<QObject>(this), ThisLoad](Result<std::string> R) {
        PostToGui(Self, [this, ThisLoad, R = std::move(R)] {
            bNarrating = false;
            if (ThisLoad != Generation) {
                emit changed();
                return;
            }
            if (R) {
                ShowNarrative(*R);
            } else {
                Error = Q(R.error().Message);
            }
            emit changed();
        });
    });
}

QString LinerNotesModel::shareTitle(const int Index) const {
    if (Index < 0 || Index >= Cards.size()) {
        return Title;
    }
    const QVariantMap C = Cards[Index].toMap();
    const QString Headline = C.value("headline").toString();
    return Headline.isEmpty() ? Title : Headline;
}

} // namespace unsignedhx
