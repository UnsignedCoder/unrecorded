#include "app/Public/Bridge/UpdateBridge.h"

#include <QDesktopServices>
#include <QPointer>
#include <QQmlEngine>
#include <QUrl>

#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Update/UpdateChecker.h"

namespace unsignedhx {

UpdateBridge::UpdateBridge(Engine* InEngine, QObject* Parent) : QObject(Parent), EngineRef(InEngine) {}

UpdateBridge* UpdateBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new UpdateBridge(AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

void UpdateBridge::check(const bool bForce) {
    if (bChecking) {
        return;
    }
    if (!EngineRef) {
        Status = tr("Update check unavailable");
        emit changed();
        return;
    }
    bChecking = true;
    if (bForce) {
        Status = tr("Checking…");
    }
    emit changed();
    EngineRef->CheckForUpdate(bForce, [this, Self = QPointer<QObject>(this), bForce](Result<UpdateCheckResult> R) {
        // Copy plain values out of the engine thread; the GUI thread owns every member.
        const bool bOk = R.has_value();
        const bool bSkipped = bOk && R->bSkippedRecentlyChecked;
        const QString Version = bOk && R->Update ? QString::fromStdString(R->Update->Version) : QString();
        const QString Page = bOk && R->Update ? QString::fromStdString(R->Update->PageUrl) : QString();
        const QString Problem = bOk ? QString() : QString::fromStdString(R.error().Message);
        PostToGui(Self, [this, bOk, bSkipped, Version, Page, Problem, bForce] {
            bChecking = false;
            if (!bOk) {
                YTM_LOG(LogUpdate, Info, "Update check failed: {}", Problem.toStdString());
                // A scheduled check fails quietly; only "Check now" says so.
                Status = bForce ? tr("Couldn't check for updates: %1").arg(Problem) : Status;
            } else if (bSkipped) {
                // Nothing new to say: keep what the last check found.
            } else if (!Version.isEmpty()) {
                if (Version != LatestVersion) {
                    bDismissed = false;
                }
                LatestVersion = Version;
                PageUrl = Page;
                Status = tr("Unrecorded %1 is available").arg(Version);
            } else {
                LatestVersion.clear();
                PageUrl.clear();
                Status = tr("You're on the latest version");
            }
            emit changed();
        });
    });
}

bool UpdateBridge::openReleasePage() const {
    // Defence in depth: UpdateChecker built this URL from a validated tag; check the prefix again.
    if (PageUrl.isEmpty() || !PageUrl.startsWith(QLatin1String(UpdateChecker::ReleasePagePrefix))) {
        return false;
    }
    const QUrl Url(PageUrl, QUrl::StrictMode);
    if (!Url.isValid() || Url.scheme() != QLatin1String("https") || Url.host() != QLatin1String("github.com")) {
        return false;
    }
    return QDesktopServices::openUrl(Url); // ExternalUrlGuard sees this too
}

void UpdateBridge::dismiss() {
    bDismissed = true;
    emit changed();
}

} // namespace unsignedhx
