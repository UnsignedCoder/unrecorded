#include "app/Public/Design/AccessibilityState.h"

#include <algorithm>

#include <QCoreApplication>
#include <QKeyEvent>
#include <QQmlEngine>
#include <QQuickItem>

#include "app/Public/Design/Theme.h"
#include "app/Public/Platform/SystemAccessibility.h"
#include "engine/Public/Core/LogCategories.h"

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace unsignedhx {

AccessibilityState::AccessibilityState() {
    if (QCoreApplication* App = QCoreApplication::instance(); App) {
        App->installEventFilter(this);
        App->installNativeEventFilter(this);
    }
    refreshSystemSettings();
}

AccessibilityState& AccessibilityState::Instance() {
    static AccessibilityState* Shared = new AccessibilityState(); // lives for the process
    return *Shared;
}

AccessibilityState* AccessibilityState::create(QQmlEngine*, QJSEngine*) {
    AccessibilityState& Shared = Instance();
    QQmlEngine::setObjectOwnership(&Shared, QQmlEngine::CppOwnership);
    return &Shared;
}

void AccessibilityState::setKeyboardNavigation(const bool bValue) {
    if (bKeyboardNavigation == bValue) {
        return;
    }
    bKeyboardNavigation = bValue;
    emit keyboardNavigationChanged();
}

void AccessibilityState::refreshSystemSettings() {
    const SystemAccessibilitySettings System = QuerySystemAccessibility();
    if (System.bReducedMotion == bReducedMotion && System.bHighContrast == bHighContrast && !System.bHighContrast) {
        return;
    }
    bReducedMotion = System.bReducedMotion;
    bHighContrast = System.bHighContrast;
    Theme::Instance().SetSystemOverrides(bReducedMotion, bHighContrast ? System.HighContrastColours : QMap<QString, QColor>());
    YTM_LOG(LogUI, Info, "System accessibility: reduced motion {}, high contrast {}", bReducedMotion, bHighContrast);
    emit systemChanged();
}

bool AccessibilityState::eventFilter(QObject* Watched, QEvent* Event) {
    switch (Event->type()) {
        case QEvent::KeyPress: {
            const int Key = static_cast<QKeyEvent*>(Event)->key();
            const bool bNavigation = Key == Qt::Key_Tab || Key == Qt::Key_Backtab || Key == Qt::Key_Up || Key == Qt::Key_Down || Key == Qt::Key_Left ||
                                     Key == Qt::Key_Right || Key == Qt::Key_Home || Key == Qt::Key_End || Key == Qt::Key_PageUp || Key == Qt::Key_PageDown ||
                                     Key == Qt::Key_F6;
            if (bNavigation) {
                setKeyboardNavigation(true);
            }
            break;
        }
        case QEvent::MouseButtonPress:
        case QEvent::TouchBegin:
            setKeyboardNavigation(false);
            break;
        default:
            break;
    }
    return QObject::eventFilter(Watched, Event);
}

bool AccessibilityState::nativeEventFilter(const QByteArray& EventType, void* Message, qintptr*) {
#ifdef Q_OS_WIN
    if (EventType == "windows_generic_MSG") {
        const auto* Msg = static_cast<const MSG*>(Message);
        if (Msg->message == WM_SETTINGCHANGE || Msg->message == WM_SYSCOLORCHANGE || Msg->message == WM_THEMECHANGED) {
            refreshSystemSettings();
        }
    }
#else
    (void)EventType;
    (void)Message;
#endif
    return false; // observe only
}

bool AccessibilityState::handlesSpace(QQuickItem* Item) {
    if (!Item) {
        return false;
    }
    for (const char* ClassName : {"QQuickAbstractButton", "QQuickTextInput", "QQuickTextEdit", "QQuickSlider", "QQuickComboBox", "QQuickTextField"}) {
        if (Item->inherits(ClassName)) {
            return true;
        }
    }
    return false;
}

void AccessibilityState::ensureVisible(QQuickItem* Item) {
    if (!Item) {
        return;
    }
    constexpr qreal Margin = 16;
    for (QQuickItem* Parent = Item->parentItem(); Parent; Parent = Parent->parentItem()) {
        if (!Parent->inherits("QQuickFlickable")) {
            continue;
        }
        auto* Content = Parent->property("contentItem").value<QQuickItem*>();
        if (!Content || !Content->isAncestorOf(Item)) {
            continue;
        }
        const QRectF Rect = Item->mapRectToItem(Content, QRectF(0, 0, Item->width(), Item->height()));
        const auto Scroll = [&](const char* PositionName, const char* OriginName, const char* SizeName, qreal Begin, qreal End, qreal Viewport) {
            const qreal Position = Parent->property(PositionName).toReal();
            const qreal Origin = Parent->property(OriginName).toReal();
            const qreal Size = Parent->property(SizeName).toReal();
            qreal Target = Position;
            if (Begin - Margin < Position) {
                Target = Begin - Margin;
            } else if (End + Margin > Position + Viewport) {
                Target = std::min(Begin - Margin, End + Margin - Viewport);
            }
            Target = std::clamp(Target, Origin, std::max(Origin, Origin + Size - Viewport));
            if (Target != Position) {
                Parent->setProperty(PositionName, Target);
            }
        };
        Scroll("contentY", "originY", "contentHeight", Rect.top(), Rect.bottom(), Parent->height());
        Scroll("contentX", "originX", "contentWidth", Rect.left(), Rect.right(), Parent->width());
    }
}

} // namespace unsignedhx
