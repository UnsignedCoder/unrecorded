// MobilePlatform on Android (ROADMAP 14.2.6, ADR-0325): the C++ half of AndroidUi.kt.
//
// Calls into Kotlin are static methods of com.unsignedhub.unrecorded.AndroidUi made from Qt's GUI
// thread; the Kotlin side posts anything that touches the window to the main thread. Calls back
// (the system snapshot, a picked file, the back gesture) arrive on Android's main thread through
// natives bound with RegisterNatives and are queued to the GUI thread, where MobilePlatform lives.

#include "app/Public/Platform/MobilePlatform.h"

#include <android/log.h>

#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QJniEnvironment>
#include <QJniObject>
#include <QMetaObject>
#include <QUrl>
#include <QtCore/qcoreapplication_platform.h>
#include <iterator>

#include "app/Public/Design/Theme.h"
#include "app/Public/Design/ThemeManager.h"

namespace unsignedhx {

namespace {
    constexpr const char* UiClass = "com/unsignedhub/unrecorded/AndroidUi";
    /** The debug builds' test hook (debug/src/.../selftest/UiCheck.kt); absent from release builds. */
    constexpr const char* UiCheckClass = "com/unsignedhub/unrecorded/selftest/UiCheck";
    /** Crash reports and the diagnostic bundle (Diagnostics.kt, 14.2.5, ADR-0322, ADR-0323). */
    constexpr const char* DiagnosticsClass = "com/unsignedhub/unrecorded/Diagnostics";
    constexpr const char* Tag = "ytm.ui";

    // AndroidUi.kt's FLAG_* and BACK_* values.
    constexpr int FlagScreenReader = 1;
    constexpr int FlagDark = 2;
    constexpr int FlagBatteryOptimized = 4;
    constexpr int FlagNotifications = 8;
    constexpr int BackStarted = 0;
    constexpr int BackProgressed = 1;
    constexpr int ToneCount = 13;
    constexpr int PaletteCount = 4;

    /** Runs Work on the GUI thread, where MobilePlatform lives. */
    template <typename Fn>
    void OnGuiThread(Fn&& Work) {
        QMetaObject::invokeMethod(&MobilePlatform::Instance(), std::forward<Fn>(Work), Qt::QueuedConnection);
    }

    /** Clears a pending Java exception so it can't surface at an unrelated JNI call. */
    /** @return True if a Java exception was pending (it is logged and cleared). */
    bool ClearException() {
        QJniEnvironment Env;
        return Env.checkAndClearExceptions(QJniEnvironment::OutputMode::Verbose);
    }

    /** One line of what MobilePlatform, Theme and ThemeManager hold now (logs and the UI check). */
    QString DescribeState(const MobilePlatform& Platform) {
        const ThemeManager* Themes = ThemeManager::create(nullptr, nullptr);
        bool bSystemOffered = false;
        for (const QVariant& Entry : Themes->GetThemes()) {
            bSystemOffered = bSystemOffered || Entry.toMap().value(QStringLiteral("id")).toString() == QLatin1String("builtin:system");
        }
        return QStringLiteral("api=%1 insets=%2,%3,%4,%5 font=%6 animator=%7 animations=%8 reader=%9 dark=%10 battery=%11 notifications=%12 "
                              "dynamicColour=%13 systemTheme=%14 theme=%15 keepScreenOn=%16 obscuredFilter=%17")
            .arg(Platform.GetApiLevel())
            .arg(Platform.GetInsetTop())
            .arg(Platform.GetInsetBottom())
            .arg(Platform.GetInsetLeft())
            .arg(Platform.GetInsetRight())
            .arg(Platform.GetFontScale())
            .arg(Platform.GetAnimatorScale())
            .arg(int(Theme::Instance().IsAnimationsEnabled()))
            .arg(int(Platform.IsScreenReaderActive()))
            .arg(int(Platform.IsDarkMode()))
            .arg(int(Platform.IsBatteryOptimized()))
            .arg(int(Platform.IsNotificationsAllowed()))
            .arg(int(Platform.IsDynamicColourAvailable()))
            .arg(int(bSystemOffered))
            .arg(Themes->GetCurrentId())
            .arg(int(Platform.IsKeepScreenOn()))
            .arg(int(Platform.IsObscuredTouchFilter()));
    }

    /** The last file the UI check's pickFile got back ("" until one arrives, "cancelled" for none). */
    QString& UiCheckPicked() {
        static QString Picked;
        return Picked;
    }

    /**
     * The test hook's actions (debug builds only, UiCheck.kt). A closed list: each one calls the
     * MobilePlatform method a screen would, on the GUI thread, and answers with what came back.
     */
    QString RunUiCheck(const QString& Action) {
        MobilePlatform& Platform = MobilePlatform::Instance();
        const QString Verb = Action.section(QLatin1Char(':'), 0, 0);
        const QString Arg = Action.section(QLatin1Char(':'), 1);
        if (Verb == QLatin1String("ping")) {
            return QStringLiteral("ok");
        }
        if (Verb == QLatin1String("state")) {
            return DescribeState(Platform);
        }
        if (Verb == QLatin1String("haptic")) {
            const bool bDone = Platform.haptic(Arg);
            return bDone ? QStringLiteral("sent %1 (count %2)").arg(Platform.GetLastHaptic()).arg(Platform.GetHapticCount())
                         : QStringLiteral("refused (haptics off, TalkBack on, or unknown kind)");
        }
        if (Verb == QLatin1String("keepScreenOn")) {
            Platform.keepScreenOnFor(QStringLiteral("uicheck"), Arg == QLatin1String("1"));
            return QStringLiteral("keepScreenOn=%1").arg(int(Platform.IsKeepScreenOn()));
        }
        if (Verb == QLatin1String("obscured")) {
            Platform.filterObscuredTouchesFor(QStringLiteral("uicheck"), Arg == QLatin1String("1"));
            return QStringLiteral("obscuredFilter=%1").arg(int(Platform.IsObscuredTouchFilter()));
        }
        if (Verb == QLatin1String("shareText")) {
            return Platform.shareText(QStringLiteral("Unrecorded UI check https://music.youtube.com/"), QStringLiteral("UI check"))
                       ? QStringLiteral("share sheet asked for")
                       : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("shareFile")) {
            const QString File = QDir::temp().filePath(QStringLiteral("uicheck-card.png"));
            QImage Card(96, 96, QImage::Format_ARGB32);
            Card.fill(QColor(0x2E, 0xC4, 0xB6));
            if (!Card.save(File, "PNG")) {
                return QStringLiteral("refused (couldn't write %1)").arg(File);
            }
            return Platform.shareFile(QUrl::fromLocalFile(File), QStringLiteral("image/png"), QStringLiteral("UI check"))
                       ? QStringLiteral("share sheet asked for %1").arg(File)
                       : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("refusedShare")) {
            // Must be refused before Kotlin sees it: a type that isn't data, and a file that isn't local.
            const bool bHtml = Platform.shareFile(QUrl::fromLocalFile(QDir::temp().filePath(QStringLiteral("uicheck-card.png"))), QStringLiteral("text/html"));
            const bool bRemote = Platform.shareFile(QUrl(QStringLiteral("https://example.invalid/x.png")), QStringLiteral("image/png"));
            return !bHtml && !bRemote ? QStringLiteral("both refused") : QStringLiteral("refused (a bad share went through)");
        }
        if (Verb == QLatin1String("pickFile")) {
            UiCheckPicked().clear();
            QObject::disconnect(&Platform, &MobilePlatform::filePicked, nullptr, nullptr);
            QObject::connect(&Platform, &MobilePlatform::filePicked, &Platform, [](const QString& Purpose, const QUrl& File) {
                if (Purpose == QLatin1String("uicheck")) {
                    UiCheckPicked() = File.isEmpty() ? QStringLiteral("cancelled") : File.toLocalFile();
                }
            });
            return Platform.pickFile(QStringLiteral("uicheck"), {QStringLiteral("application/json"), QStringLiteral("text/plain")})
                       ? QStringLiteral("picker asked for")
                       : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("picked")) {
            return UiCheckPicked().isEmpty() ? QStringLiteral("nothing yet") : QStringLiteral("picked %1").arg(UiCheckPicked());
        }
        if (Verb == QLatin1String("settings")) {
            return Platform.openSystemSettings(Arg) ? QStringLiteral("opened %1").arg(Arg) : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("notifications")) {
            return Platform.requestNotifications() ? QStringLiteral("asked") : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("diagnostics")) {
            const qsizetype Reports = Platform.crashReports().size();
            return Platform.shareDiagnosticBundle() ? QStringLiteral("bundle asked for (%1 reports)").arg(Reports) : QStringLiteral("refused");
        }
        if (Verb == QLatin1String("cert")) {
            const QString Sha = Platform.GetSigningCertificateSha256();
            return Sha.isEmpty() ? QStringLiteral("refused (empty)") : Sha;
        }
        if (Verb == QLatin1String("leave")) {
            Platform.moveTaskToBack();
            return QStringLiteral("moved to back");
        }
        return QStringLiteral("refused (unknown action)");
    }

    jstring NativeUiCheck(JNIEnv* Env, jclass, jstring Action) {
        QString Name;
        if (Action) {
            const char* Chars = Env->GetStringUTFChars(Action, nullptr);
            Name = QString::fromUtf8(Chars ? Chars : "").left(64);
            if (Chars) {
                Env->ReleaseStringUTFChars(Action, Chars);
            }
        }
        QString Answer;
        QMetaObject::invokeMethod(&MobilePlatform::Instance(), [&Answer, Name] { Answer = RunUiCheck(Name); }, Qt::BlockingQueuedConnection);
        return Env->NewStringUTF(Answer.toUtf8().constData());
    }

    void NativeSystemState(JNIEnv* Env, jclass, jint ApiLevel, jfloatArray Insets, jfloat FontScale, jfloat AnimatorScale, jint Flags,
                           jintArray Palette) {
        MobilePlatform::SystemState State;
        State.ApiLevel = ApiLevel;
        if (Insets && Env->GetArrayLength(Insets) == 4) {
            jfloat Values[4] = {};
            Env->GetFloatArrayRegion(Insets, 0, 4, Values);
            State.InsetTop = Values[0];
            State.InsetBottom = Values[1];
            State.InsetLeft = Values[2];
            State.InsetRight = Values[3];
        }
        State.FontScale = FontScale;
        State.AnimatorScale = AnimatorScale;
        State.bScreenReader = (Flags & FlagScreenReader) != 0;
        State.bDarkMode = (Flags & FlagDark) != 0;
        State.bBatteryOptimized = (Flags & FlagBatteryOptimized) != 0;
        State.bNotificationsAllowed = (Flags & FlagNotifications) != 0;
        // accent1, accent2, neutral1, neutral2, each 13 tones lightest first (ToneSteps' order).
        if (Palette && Env->GetArrayLength(Palette) == ToneCount * PaletteCount) {
            jint Colours[ToneCount * PaletteCount] = {};
            Env->GetIntArrayRegion(Palette, 0, ToneCount * PaletteCount, Colours);
            DynamicColourTheme::Tones* Targets[PaletteCount] = {&State.Palette.Accent1, &State.Palette.Accent2, &State.Palette.Neutral1,
                                                                &State.Palette.Neutral2};
            const QList<int>& Steps = DynamicColourTheme::ToneSteps();
            for (int P = 0; P < PaletteCount; ++P) {
                for (int T = 0; T < ToneCount && T < Steps.size(); ++T) {
                    Targets[P]->insert(Steps.at(T), QColor::fromRgba(static_cast<QRgb>(Colours[P * ToneCount + T])));
                }
            }
        }
        OnGuiThread([State] {
            MobilePlatform& Platform = MobilePlatform::Instance();
            Platform.UpdateSystemState(State);
            // What the UI made of it (the emulator checks read this next to Kotlin's "state:" line).
            __android_log_print(ANDROID_LOG_INFO, Tag, "native state: %s", qPrintable(DescribeState(Platform)));
        });
    }

    void NativeFilePicked(JNIEnv* Env, jclass, jstring Path) {
        QString File;
        if (Path) {
            const char* Chars = Env->GetStringUTFChars(Path, nullptr);
            File = QString::fromUtf8(Chars ? Chars : "");
            if (Chars) {
                Env->ReleaseStringUTFChars(Path, Chars);
            }
        }
        OnGuiThread([File] { MobilePlatform::Instance().DeliverPickedFile(File.isEmpty() ? QUrl() : QUrl::fromLocalFile(File)); });
    }

    void NativeBackGesture(JNIEnv*, jclass, jint Phase, jfloat Progress, jboolean bFromLeft) {
        const MobilePlatform::BackPhase Step = Phase == BackStarted      ? MobilePlatform::BackPhase::Started
                                               : Phase == BackProgressed ? MobilePlatform::BackPhase::Progressed
                                                                         : MobilePlatform::BackPhase::Cancelled;
        const bool bLeft = bFromLeft == JNI_TRUE;
        const qreal Amount = Progress;
        OnGuiThread([Step, Amount, bLeft] { MobilePlatform::Instance().DeliverBackGesture(Step, Amount, bLeft); });
    }

    /**
     * The JNI AndroidUi (ADR-0325). Binds the natives when it is created (MobilePlatform's first use,
     * on the GUI thread, after Qt loaded this library), then tells Kotlin it may call them.
     */
    class AndroidMobilePlatformBackend final : public IMobilePlatformBackend {
    public:
        AndroidMobilePlatformBackend() {
            static const JNINativeMethod Methods[] = {
                {"nativeSystemState", "(I[FFFI[I)V", reinterpret_cast<void*>(&NativeSystemState)},
                {"nativeFilePicked", "(Ljava/lang/String;)V", reinterpret_cast<void*>(&NativeFilePicked)},
                {"nativeBackGesture", "(IFZ)V", reinterpret_cast<void*>(&NativeBackGesture)},
            };
            QJniEnvironment Env;
            bReady = Env.registerNativeMethods(UiClass, Methods, static_cast<int>(std::size(Methods)));
            if (!bReady) {
                qWarning("AndroidUi: RegisterNatives failed; the phone UI gets no system state");
                return;
            }
            // Debug builds carry the test hook; release builds don't have the class.
            if (Env.findClass(UiCheckClass)) {
                static const JNINativeMethod CheckMethods[] = {
                    {"nativeRun", "(Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(&NativeUiCheck)},
                };
                if (!Env.registerNativeMethods(UiCheckClass, CheckMethods, 1)) {
                    qWarning("AndroidUi: the UI check's natives didn't bind");
                }
            }
            ClearException();
            QJniObject::callStaticMethod<void>(UiClass, "onNativeReady", "()V");
            ClearException();
        }

        void PerformHaptic(const int Constant) override { CallVoid("performHaptic", "(I)V", static_cast<jint>(Constant)); }
        void MoveTaskToBack() override { CallVoid("moveTaskToBack", "()V"); }

        bool PickFile(const QStringList& MimeTypes, const qint64 MaxBytes) override {
            if (!bReady) {
                return false;
            }
            QJniEnvironment Env;
            jclass StringClass = Env->FindClass("java/lang/String");
            jobjectArray Types = Env->NewObjectArray(static_cast<jsize>(MimeTypes.size()), StringClass, nullptr);
            for (qsizetype I = 0; I < MimeTypes.size(); ++I) {
                QJniObject Type = QJniObject::fromString(MimeTypes.at(I));
                Env->SetObjectArrayElement(Types, static_cast<jsize>(I), Type.object<jstring>());
            }
            const jboolean bStarted = QJniObject::callStaticMethod<jboolean>(UiClass, "pickFile", "([Ljava/lang/String;J)Z", Types, static_cast<jlong>(MaxBytes));
            Env->DeleteLocalRef(Types);
            Env->DeleteLocalRef(StringClass);
            ClearException();
            return bStarted == JNI_TRUE;
        }

        QString SigningCertificateSha256() const override {
            if (!bReady) {
                return {};
            }
            const QString Out = QJniObject::callStaticObjectMethod(UiClass, "signingCertificateSha256", "()Ljava/lang/String;").toString();
            ClearException();
            return Out;
        }

        void SetKeepScreenOn(const bool bOn) override { CallVoid("setKeepScreenOn", "(Z)V", static_cast<jboolean>(bOn)); }
        void SetObscuredTouchFilter(const bool bOn) override { CallVoid("setObscuredTouchFilter", "(Z)V", static_cast<jboolean>(bOn)); }

        bool Share(const QString& Text, const QString& Subject, const QString& FilePath, const QString& MimeType) override {
            if (!bReady) {
                return false;
            }
            const jboolean bShown = QJniObject::callStaticMethod<jboolean>(
                UiClass, "share", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z", QJniObject::fromString(Text).object<jstring>(),
                QJniObject::fromString(Subject).object<jstring>(), QJniObject::fromString(FilePath).object<jstring>(),
                QJniObject::fromString(MimeType).object<jstring>());
            ClearException();
            return bShown == JNI_TRUE;
        }

        bool OpenSystemSettings(const QString& Page) override {
            if (!bReady) {
                return false;
            }
            const jboolean bOpened =
                QJniObject::callStaticMethod<jboolean>(UiClass, "openSystemSettings", "(Ljava/lang/String;)Z", QJniObject::fromString(Page).object<jstring>());
            ClearException();
            return bOpened == JNI_TRUE;
        }

        bool RequestNotifications() override {
            if (!bReady) {
                return false;
            }
            const jboolean bAsked = QJniObject::callStaticMethod<jboolean>(UiClass, "requestNotifications", "()Z");
            ClearException();
            return bAsked == JNI_TRUE;
        }

        bool ShareDiagnosticBundle() override {
            const QJniObject Context = QNativeInterface::QAndroidApplication::context();
            if (!Context.isValid()) {
                return false;
            }
            QJniObject::callStaticMethod<void>(DiagnosticsClass, "shareBundle", "(Landroid/content/Context;)V", Context.object());
            return !ClearException();
        }

        QStringList CrashReports() const override {
            const QJniObject Context = QNativeInterface::QAndroidApplication::context();
            if (!Context.isValid()) {
                return {};
            }
            const QJniObject Names =
                QJniObject::callStaticObjectMethod(DiagnosticsClass, "reportNames", "(Landroid/content/Context;)Ljava/lang/String;", Context.object());
            ClearException();
            return Names.isValid() ? Names.toString().split(QLatin1Char('\n'), Qt::SkipEmptyParts) : QStringList();
        }

    private:
        template <typename... Args>
        void CallVoid(const char* Name, const char* Signature, Args... Values) const {
            if (!bReady) {
                return;
            }
            QJniObject::callStaticMethod<void>(UiClass, Name, Signature, Values...);
            ClearException();
        }

        bool bReady = false;
    };
} // namespace

std::unique_ptr<IMobilePlatformBackend> CreateMobilePlatformBackend() { return std::make_unique<AndroidMobilePlatformBackend>(); }

} // namespace unsignedhx
