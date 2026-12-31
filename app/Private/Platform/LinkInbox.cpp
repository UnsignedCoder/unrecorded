#include "app/Public/Platform/LinkInbox.h"

#include <utility>

#include <QCoreApplication>
#include <QMetaObject>
#include <QQmlEngine>

#include "app/Public/Platform/LinkIntake.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

LinkInbox::LinkInbox(QObject* Parent) : QObject(Parent) {}

LinkInbox& LinkInbox::Instance() {
    static LinkInbox* Shared = new LinkInbox(); // lives for the process; QML must not delete it
    return *Shared;
}

LinkInbox* LinkInbox::create(QQmlEngine*, QJSEngine*) {
    LinkInbox& Shared = Instance();
    QQmlEngine::setObjectOwnership(&Shared, QQmlEngine::CppOwnership);
    return &Shared;
}

void LinkInbox::Post(const QString& Source, const QString& Text) {
    LinkInbox& Inbox = Instance();
    QMetaObject::invokeMethod(&Inbox, [&Inbox, Source, Text] { Inbox.deliver(Source, Text); }, Qt::QueuedConnection);
}

void LinkInbox::deliver(const QString& Source, const QString& Text) {
    LinkIntake::Source From = LinkIntake::Source::View;
    QVariantMap Action;
    if (!LinkIntake::SourceFromName(Source, From)) {
        Action = {{QStringLiteral("kind"), QStringLiteral("refused")}, {QStringLiteral("reason"), QStringLiteral("unknown source")}};
    } else {
        Action = LinkIntake::Decide(From, Text);
    }
    const QString Kind = Action.value(QStringLiteral("kind")).toString();
    // Our own names only (the source string itself could be anything).
    const char* SourceName = Kind == QLatin1String("refused") && !LinkIntake::SourceFromName(Source, From) ? "unknown"
                             : From == LinkIntake::Source::View                                          ? "view"
                                                                                                         : "share";
    if (Kind == QLatin1String("refused")) {
        // The reason only: it names the rule that failed, never the link (LinkRouter).
        YTM_LOG(LogPlatform, Info, "Refused a link ({}): {}", SourceName, Action.value(QStringLiteral("reason")).toString().toStdString());
    } else {
        YTM_LOG(LogPlatform, Info, "A link ({}): {}", SourceName, Kind.toStdString());
    }
    if (bReady) {
        Emit(Action);
        return;
    }
    Pending.push_back(Action);
    while (Pending.size() > MaxPending) {
        Pending.pop_front();
    }
    emit changed();
}

void LinkInbox::ready() {
    if (bReady) {
        return;
    }
    bReady = true;
    const QList<QVariantMap> Waiting = std::exchange(Pending, {});
    emit changed();
    for (const QVariantMap& Action : Waiting) {
        Emit(Action);
    }
}

void LinkInbox::reset() {
    Pending.clear();
    Last.clear();
    Delivered = 0;
    bReady = false;
    emit changed();
}

void LinkInbox::Emit(const QVariantMap& Action) {
    Last = Action;
    ++Delivered;
    emit changed();
    emit linkAction(Action);
}

} // namespace unsignedhx
