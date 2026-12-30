#include "app/Public/Platform/MobilePlatform.h"

#include <algorithm>
#include <utility>

#include <QColor>
#include <QQmlEngine>

#include "app/Public/Design/Theme.h"
#include "app/Public/Design/ThemeManager.h"

namespace unsignedhx {

namespace {
    // android.view.HapticFeedbackConstants. CONFIRM, REJECT, GESTURE_START/END are API 30;
    // TOGGLE_ON/OFF and SEGMENT_TICK are API 34 (values and levels unverified against the
    // reference page: check them on a device in 14.5.0, MOBILE_UX.md "Haptics").
    constexpr int LongPress = 0;
    constexpr int VirtualKey = 1;
    constexpr int ClockTick = 4;
    constexpr int ContextClick = 6;
    constexpr int GestureStart = 12;
    constexpr int GestureEnd = 13;
    constexpr int Confirm = 16;
    constexpr int Reject = 17;
    constexpr int ToggleOn = 21;
    constexpr int ToggleOff = 22;
    constexpr int SegmentTick = 26;
} // namespace

MobilePlatform::MobilePlatform(QObject* Parent) : QObject(Parent), Backend(CreateMobilePlatformBackend()) {}

MobilePlatform& MobilePlatform::Instance() {
    static MobilePlatform* Shared = new MobilePlatform(); // lives for the process; QML must not delete it
    return *Shared;
}

MobilePlatform* MobilePlatform::create(QQmlEngine*, QJSEngine*) {
    MobilePlatform& Shared = Instance();
    QQmlEngine::setObjectOwnership(&Shared, QQmlEngine::CppOwnership);
    return &Shared;
}

bool MobilePlatform::IsAndroid() const {
#ifdef Q_OS_ANDROID
    return true;
#else
    return false;
#endif
}

int MobilePlatform::HapticConstant(const QString& Kind, const int ApiLevel) {
    const bool bApi30 = ApiLevel >= 30;
    const bool bApi34 = ApiLevel >= 34;
    if (Kind == QLatin1String("confirm")) {
        return bApi30 ? Confirm : VirtualKey;
    }
    if (Kind == QLatin1String("longPress")) {
        return LongPress;
    }
    if (Kind == QLatin1String("virtualKey")) {
        return VirtualKey;
    }
    if (Kind == QLatin1String("gestureStart")) {
        return bApi30 ? GestureStart : ClockTick;
    }
    if (Kind == QLatin1String("gestureEnd")) {
        return bApi30 ? GestureEnd : ClockTick;
    }
    if (Kind == QLatin1String("segmentTick")) {
        return bApi34 ? SegmentTick : ClockTick;
    }
    if (Kind == QLatin1String("toggleOn")) {
        return bApi34 ? ToggleOn : ContextClick;
    }
    if (Kind == QLatin1String("toggleOff")) {
        return bApi34 ? ToggleOff : ContextClick;
    }
    if (Kind == QLatin1String("reject")) {
        return bApi30 ? Reject : -1;
    }
    return -1;
}

void MobilePlatform::UpdateSystemState(const SystemState& NewState) {
    State = NewState;
    State.FontScale = std::clamp(State.FontScale, 0.5, 3.0);
    State.AnimatorScale = std::clamp(State.AnimatorScale, 0.0, 10.0);
    for (qreal* Inset : {&State.InsetTop, &State.InsetBottom, &State.InsetLeft, &State.InsetRight}) {
        *Inset = std::clamp(*Inset, 0.0, 400.0);
    }
    Theme::Instance().SetSystemMotionScale(State.AnimatorScale);
    // Dynamic colour is Android 12+ (API 31); Android 11 never shows the theme (ADR-0260).
    QJsonObject Document;
    if (State.ApiLevel >= 31 && DynamicColourTheme::IsComplete(State.Palette)) {
        Document = DynamicColourTheme::Build(State.Palette, State.bDarkMode);
    }
    bDynamicColour = !Document.isEmpty();
    ThemeManager* Themes = ThemeManager::create(nullptr, nullptr);
    Themes->SetSystemColours(Document);
    // The phone's light or dark mode picks the theme while "follow the system" is on (ADR-0316).
    // The desktop's comes from Qt's colour scheme, so only the phone UI reports it here.
    if (Theme::Instance().IsMobile()) {
        Themes->SetSystemDark(State.bDarkMode);
    }
    emit changed();
}

bool MobilePlatform::haptic(const QString& Kind) {
    if (!bHapticsEnabled || State.bScreenReader) {
        return false;
    }
    const int Constant = HapticConstant(Kind, IsAndroid() ? State.ApiLevel : std::max(State.ApiLevel, 34));
    if (Constant < 0) {
        return false;
    }
    Backend->PerformHaptic(Constant);
    LastHaptic = Kind;
    ++HapticCount;
    emit hapticPerformed(Kind);
    return true;
}

void MobilePlatform::moveTaskToBack() {
    Backend->MoveTaskToBack();
    emit taskMovedToBack();
}

bool MobilePlatform::pickFile(const QString& Purpose, const QStringList& MimeTypes) {
    if (!PickPurpose.isEmpty()) {
        return true; // one picker at a time: the waiting one answers
    }
    PickPurpose = Purpose.isEmpty() ? QStringLiteral("file") : Purpose.left(40);
    if (bSimulatedPick) {
        bSimulatedPick = false;
        const QUrl File = SimulatedPick.isEmpty() ? QUrl() : QUrl(SimulatedPick);
        emit pickingFileChanged();
        QMetaObject::invokeMethod(this, [this, File] { DeliverPickedFile(File); }, Qt::QueuedConnection);
        return true;
    }
    if (!Backend->PickFile(MimeTypes, MaxPickedBytes)) {
        PickPurpose.clear();
        return false;
    }
    emit pickingFileChanged();
    return true;
}

void MobilePlatform::DeliverPickedFile(const QUrl& File) {
    if (PickPurpose.isEmpty()) {
        return; // nobody asked (a stale answer)
    }
    const QString Purpose = std::exchange(PickPurpose, QString());
    emit pickingFileChanged();
    // Only local files: the backend copies the document into the app's cache first (ADR-0318).
    emit filePicked(Purpose, File.isLocalFile() ? File : QUrl());
}

QString MobilePlatform::GetSigningCertificateSha256() const {
    if (!IsAndroid() && !SimulatedCertificate.isEmpty()) {
        return SimulatedCertificate;
    }
    return Backend->SigningCertificateSha256();
}

bool MobilePlatform::simulate(const QVariantMap& Values) {
    if (IsAndroid()) {
        return false;
    }
    SystemState Next = Values.value("reset").toBool() ? SystemState{} : State;
    if (Values.value("reset").toBool()) {
        SimulatedCertificate.clear();
        bSimulatedPick = false;
        SimulatedPick.clear();
    }
    if (Values.contains("signingCertificate")) {
        SimulatedCertificate = Values.value("signingCertificate").toString().left(200);
    }
    if (Values.contains("pickedFile")) {
        bSimulatedPick = true;
        SimulatedPick = Values.value("pickedFile").toString();
    }
    const auto Real = [&Values](const char* Key, qreal& Out) {
        if (Values.contains(QLatin1String(Key))) {
            Out = Values.value(QLatin1String(Key)).toReal();
        }
    };
    Real("insetTop", Next.InsetTop);
    Real("insetBottom", Next.InsetBottom);
    Real("insetLeft", Next.InsetLeft);
    Real("insetRight", Next.InsetRight);
    Real("fontScale", Next.FontScale);
    Real("animatorScale", Next.AnimatorScale);
    if (Values.contains("screenReader")) {
        Next.bScreenReader = Values.value("screenReader").toBool();
    }
    if (Values.contains("apiLevel")) {
        Next.ApiLevel = Values.value("apiLevel").toInt();
    }
    if (Values.contains("darkMode")) {
        Next.bDarkMode = Values.value("darkMode").toBool();
    }
    if (Values.contains("seed")) {
        const QColor Seed(Values.value("seed").toString());
        Next.Palette = Seed.isValid() ? DynamicColourTheme::TonesFromSeed(Seed) : DynamicColourTheme::Palette{};
    }
    UpdateSystemState(Next);
    // A simulated phone (the preview, QML tests on the desktop form factor) drives "follow the
    // system" too; a real desktop's mode comes from Qt's colour scheme (ADR-0316).
    if (!Theme::Instance().IsMobile() && (Values.contains("darkMode") || Values.value("reset").toBool())) {
        ThemeManager::create(nullptr, nullptr)->SetSystemDark(Next.bDarkMode);
    }
    return true;
}

void MobilePlatform::SetHapticsEnabled(const bool bEnabled) {
    if (bEnabled == bHapticsEnabled) {
        return;
    }
    bHapticsEnabled = bEnabled;
    emit changed();
}

} // namespace unsignedhx
