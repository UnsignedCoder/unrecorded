#include "app/Public/Platform/HotkeyChord.h"

#include <array>

#include <QStringList>
#include <Qt>

namespace unsignedhx {

namespace {
    /** One named key: canonical name, Win32 VK, and the Qt key that produces it. */
    struct NamedKey {
        const char* Name;
        std::uint32_t Vk;
        int QtKey;
    };

    /** Non-alphanumeric keys we offer (letters, digits and F-keys are generated). */
    constexpr std::array<NamedKey, 11> SpecialKeys{{
        {"Space", 0x20, Qt::Key_Space},
        {"PageUp", 0x21, Qt::Key_PageUp},
        {"PageDown", 0x22, Qt::Key_PageDown},
        {"End", 0x23, Qt::Key_End},
        {"Home", 0x24, Qt::Key_Home},
        {"Left", 0x25, Qt::Key_Left},
        {"Up", 0x26, Qt::Key_Up},
        {"Right", 0x27, Qt::Key_Right},
        {"Down", 0x28, Qt::Key_Down},
        {"Insert", 0x2D, Qt::Key_Insert},
        {"Delete", 0x2E, Qt::Key_Delete},
    }};

    /** The VK for a canonical or alias key name (case-insensitive), or 0. */
    std::uint32_t KeyFromName(const QString& Raw) {
        const QString Name = Raw.toLower();
        if (Name.size() == 1) {
            const char16_t U = Name.at(0).unicode();
            if (U >= u'a' && U <= u'z') {
                return static_cast<std::uint32_t>(U - u'a' + 0x41);
            }
            if (U >= u'0' && U <= u'9') {
                return static_cast<std::uint32_t>(U - u'0' + 0x30);
            }
            return 0;
        }
        if (Name.startsWith(u'f')) {
            bool bOk = false;
            const int N = Name.mid(1).toInt(&bOk);
            if (bOk && N >= 1 && N <= 24 && Name.mid(1) == QString::number(N)) {
                return static_cast<std::uint32_t>(0x70 + N - 1);
            }
            return 0;
        }
        if (Name.startsWith(QLatin1String("num")) && Name.size() == 4) {
            const char16_t U = Name.at(3).unicode();
            if (U >= u'0' && U <= u'9') {
                return static_cast<std::uint32_t>(0x60 + (U - u'0'));
            }
            return 0;
        }
        static const QList<std::pair<QString, QString>> Aliases{
            {QStringLiteral("pgup"), QStringLiteral("pageup")}, {QStringLiteral("pgdn"), QStringLiteral("pagedown")},
            {QStringLiteral("del"), QStringLiteral("delete")},  {QStringLiteral("ins"), QStringLiteral("insert")},
        };
        QString Canonical = Name;
        for (const auto& [From, To] : Aliases) {
            if (Name == From) {
                Canonical = To;
            }
        }
        for (const NamedKey& Key : SpecialKeys) {
            if (Canonical == QString::fromLatin1(Key.Name).toLower()) {
                return Key.Vk;
            }
        }
        return 0;
    }

    /** Canonical name of a VK we offer, or empty. */
    QString NameFromKey(const std::uint32_t Vk) {
        if (Vk >= 0x41 && Vk <= 0x5A) {
            return QString(QChar(static_cast<char16_t>(Vk)));
        }
        if (Vk >= 0x30 && Vk <= 0x39) {
            return QString(QChar(static_cast<char16_t>(Vk)));
        }
        if (Vk >= 0x70 && Vk <= 0x87) {
            return QStringLiteral("F%1").arg(Vk - 0x70 + 1);
        }
        if (Vk >= 0x60 && Vk <= 0x69) {
            return QStringLiteral("Num%1").arg(Vk - 0x60);
        }
        for (const NamedKey& Key : SpecialKeys) {
            if (Key.Vk == Vk) {
                return QString::fromLatin1(Key.Name);
            }
        }
        return {};
    }

    /** The rules every chord must pass (see the class doc). */
    Result<HotkeyChord> Checked(const HotkeyChord Chord) {
        if (!Chord.IsValid() || NameFromKey(Chord.VirtualKey).isEmpty()) {
            return MakeError(ErrorCode::InvalidArgument, "that key can't be a global shortcut");
        }
        const bool bHighFunctionKey = Chord.VirtualKey >= 0x7C && Chord.VirtualKey <= 0x87; // F13..F24
        const bool bStrongModifier = (Chord.Modifiers & (HotkeyChord::Control | HotkeyChord::Alt | HotkeyChord::Win)) != 0;
        if (!bStrongModifier && !bHighFunctionKey) {
            return MakeError(ErrorCode::InvalidArgument, "add Ctrl, Alt or Win so the key still works in other programs");
        }
        return Chord;
    }
} // namespace

Result<HotkeyChord> HotkeyChord::Parse(const QString& Text) {
    const QString Trimmed = Text.trimmed();
    if (Trimmed.isEmpty()) {
        return MakeError(ErrorCode::InvalidArgument, "no shortcut");
    }
    if (Trimmed.size() > 64) {
        return MakeError(ErrorCode::InvalidArgument, "shortcut too long");
    }
    HotkeyChord Out;
    const QStringList Parts = Trimmed.split(u'+');
    for (const QString& RawPart : Parts) {
        const QString Part = RawPart.trimmed().toLower();
        if (Part.isEmpty()) {
            return MakeError(ErrorCode::InvalidArgument, "empty part in the shortcut");
        }
        std::uint32_t Mod = 0;
        if (Part == QLatin1String("ctrl") || Part == QLatin1String("control")) {
            Mod = Control;
        } else if (Part == QLatin1String("alt")) {
            Mod = Alt;
        } else if (Part == QLatin1String("shift")) {
            Mod = Shift;
        } else if (Part == QLatin1String("win") || Part == QLatin1String("meta") || Part == QLatin1String("super")) {
            Mod = Win;
        }
        if (Mod != 0) {
            if ((Out.Modifiers & Mod) != 0) {
                return MakeError(ErrorCode::InvalidArgument, "a modifier appears twice");
            }
            Out.Modifiers |= Mod;
            continue;
        }
        if (Out.VirtualKey != 0) {
            return MakeError(ErrorCode::InvalidArgument, "a shortcut has exactly one key");
        }
        Out.VirtualKey = KeyFromName(Part);
        if (Out.VirtualKey == 0) {
            return MakeError(ErrorCode::InvalidArgument, "unknown key in the shortcut");
        }
    }
    return Checked(Out);
}

Result<HotkeyChord> HotkeyChord::FromQtKey(const int QtKey, const int QtModifiers) {
    HotkeyChord Out;
    if (QtModifiers & Qt::ControlModifier) Out.Modifiers |= Control;
    if (QtModifiers & Qt::AltModifier) Out.Modifiers |= Alt;
    if (QtModifiers & Qt::ShiftModifier) Out.Modifiers |= Shift;
    if (QtModifiers & Qt::MetaModifier) Out.Modifiers |= Win;
    const bool bKeypad = (QtModifiers & Qt::KeypadModifier) != 0;
    if (QtKey >= Qt::Key_A && QtKey <= Qt::Key_Z) {
        Out.VirtualKey = static_cast<std::uint32_t>(0x41 + (QtKey - Qt::Key_A));
    } else if (QtKey >= Qt::Key_0 && QtKey <= Qt::Key_9) {
        Out.VirtualKey = static_cast<std::uint32_t>((bKeypad ? 0x60 : 0x30) + (QtKey - Qt::Key_0));
    } else if (QtKey >= Qt::Key_F1 && QtKey <= Qt::Key_F24) {
        Out.VirtualKey = static_cast<std::uint32_t>(0x70 + (QtKey - Qt::Key_F1));
    } else {
        for (const NamedKey& Key : SpecialKeys) {
            if (Key.QtKey == QtKey) {
                Out.VirtualKey = Key.Vk;
            }
        }
    }
    if (Out.VirtualKey == 0) {
        return MakeError(ErrorCode::InvalidArgument, "that key can't be a global shortcut");
    }
    return Checked(Out);
}

QString HotkeyChord::ToString() const {
    const QString Key = NameFromKey(VirtualKey);
    if (Key.isEmpty()) {
        return {};
    }
    QStringList Parts;
    if (Modifiers & Control) Parts << QStringLiteral("Ctrl");
    if (Modifiers & Alt) Parts << QStringLiteral("Alt");
    if (Modifiers & Shift) Parts << QStringLiteral("Shift");
    if (Modifiers & Win) Parts << QStringLiteral("Win");
    Parts << Key;
    return Parts.join(u'+');
}

} // namespace unsignedhx
