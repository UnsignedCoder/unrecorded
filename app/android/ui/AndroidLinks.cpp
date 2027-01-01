// The Qt side of LinkIntents.kt (ROADMAP 14.2.4, ADR-0320): drains the intents MainActivity
// collected into LinkInbox, at start (a cold-start link) and whenever Kotlin says a new one came
// (onNewIntent). The text stays untrusted: LinkInbox parses it with LinkRouter.

#include "app/android/ui/AndroidLinks.h"

#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaObject>
#include <QPointer>

#include "app/Public/Platform/LinkInbox.h"

namespace unsignedhx::android {
namespace {

constexpr const char* LinkIntentsClass = "com/unsignedhub/unrecorded/LinkIntents";

/** Pulls every waiting intent from Kotlin into LinkInbox (GUI thread). */
void Drain() {
    const QJniObject Items = QJniObject::callStaticObjectMethod(LinkIntentsClass, "drain", "()[Ljava/lang/String;");
    QJniEnvironment Env;
    if (Env.checkAndClearExceptions() || !Items.isValid()) {
        return;
    }
    auto Array = static_cast<jobjectArray>(Items.object());
    const jsize Count = Env->GetArrayLength(Array);
    for (jsize I = 0; I + 1 < Count; I += 2) {
        auto Source = static_cast<jstring>(Env->GetObjectArrayElement(Array, I));
        auto Text = static_cast<jstring>(Env->GetObjectArrayElement(Array, I + 1));
        LinkInbox::Instance().deliver(QJniObject(Source).toString(), QJniObject(Text).toString());
        Env->DeleteLocalRef(Source);
        Env->DeleteLocalRef(Text);
    }
}

/** LinkIntents.nativeLinkArrived, on Android's main thread: drain on Qt's. */
void NativeLinkArrived(JNIEnv*, jclass) {
    QCoreApplication* App = QCoreApplication::instance();
    if (!App) {
        return; // Qt's main() isn't running; its next start drains
    }
    QMetaObject::invokeMethod(App, [] { Drain(); }, Qt::QueuedConnection);
}

} // namespace

bool InstallLinkIntake() {
    LinkInbox::Instance(); // created on the GUI thread
    static bool bRegistered = false;
    if (!bRegistered) {
        const JNINativeMethod Methods[] = {{"nativeLinkArrived", "()V", reinterpret_cast<void*>(&NativeLinkArrived)}};
        QJniEnvironment Env;
        if (!Env.registerNativeMethods(LinkIntentsClass, Methods, 1)) {
            return false;
        }
        bRegistered = true;
    }
    Drain();
    return true;
}

} // namespace unsignedhx::android
