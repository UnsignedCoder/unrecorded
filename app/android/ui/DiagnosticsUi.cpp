#include "app/android/ui/DiagnosticsUi.h"

#include <QJniEnvironment>
#include <QJniObject>
#include <QCoreApplication>
#include <QtCore/qcoreapplication_platform.h>

namespace unsignedhx::android {

namespace {
constexpr const char* DiagnosticsClass = "com/unsignedhub/unrecorded/Diagnostics";
}

void DiagnosticsUi::shareBundle() {
    const QJniObject Context = QNativeInterface::QAndroidApplication::context();
    QJniObject::callStaticMethod<void>(DiagnosticsClass, "shareBundle", "(Landroid/content/Context;)V", Context.object());
    QJniEnvironment().checkAndClearExceptions();
}

QString DiagnosticsUi::Reports() const {
    const QJniObject Context = QNativeInterface::QAndroidApplication::context();
    const QJniObject Text = QJniObject::callStaticObjectMethod(DiagnosticsClass, "reportNames", "(Landroid/content/Context;)Ljava/lang/String;",
                                                               Context.object());
    QJniEnvironment().checkAndClearExceptions();
    return Text.isValid() ? Text.toString() : QString();
}

} // namespace unsignedhx::android
