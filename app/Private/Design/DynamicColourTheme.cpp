#include "app/Public/Design/DynamicColourTheme.h"

#include <algorithm>
#include <cmath>

namespace unsignedhx {

namespace {
    /** sRGB channel (0..1) to linear light. */
    double ToLinear(const double Channel) {
        return Channel <= 0.04045 ? Channel / 12.92 : std::pow((Channel + 0.055) / 1.055, 2.4);
    }
    /** Linear light to an sRGB channel (0..1, unclamped). */
    double FromLinear(const double Channel) {
        return Channel <= 0.0031308 ? Channel * 12.92 : 1.055 * std::pow(Channel, 1.0 / 2.4) - 0.055;
    }

    /** CIELAB (D65) of an opaque colour. */
    struct Lab {
        double L;
        double A;
        double B;
    };
    constexpr double Xn = 0.95047;
    constexpr double Yn = 1.0;
    constexpr double Zn = 1.08883;

    Lab ToLab(const QColor& Colour) {
        const double R = ToLinear(Colour.redF()), G = ToLinear(Colour.greenF()), Bl = ToLinear(Colour.blueF());
        const double X = 0.4124564 * R + 0.3575761 * G + 0.1804375 * Bl;
        const double Y = 0.2126729 * R + 0.7151522 * G + 0.0721750 * Bl;
        const double Z = 0.0193339 * R + 0.1191920 * G + 0.9503041 * Bl;
        const auto F = [](const double T) { return T > 216.0 / 24389.0 ? std::cbrt(T) : (24389.0 / 27.0 * T + 16.0) / 116.0; };
        const double Fx = F(X / Xn), Fy = F(Y / Yn), Fz = F(Z / Zn);
        return {116.0 * Fy - 16.0, 500.0 * (Fx - Fy), 200.0 * (Fy - Fz)};
    }

    /** A Lab colour as sRGB, or false when it lies outside the sRGB gamut. */
    bool FromLab(const Lab& In, QColor& Out) {
        const double Fy = (In.L + 16.0) / 116.0, Fx = Fy + In.A / 500.0, Fz = Fy - In.B / 200.0;
        const auto Inverse = [](const double T) { return T * T * T > 216.0 / 24389.0 ? T * T * T : (116.0 * T - 16.0) * 27.0 / 24389.0; };
        const double X = Xn * Inverse(Fx), Y = Yn * Inverse(Fy), Z = Zn * Inverse(Fz);
        const double R = FromLinear(3.2404542 * X - 1.5371385 * Y - 0.4985314 * Z);
        const double G = FromLinear(-0.9692660 * X + 1.8760108 * Y + 0.0415560 * Z);
        const double B = FromLinear(0.0556434 * X - 0.2040259 * Y + 1.0572252 * Z);
        constexpr double Slack = 0.0005;
        if (R < -Slack || R > 1 + Slack || G < -Slack || G > 1 + Slack || B < -Slack || B > 1 + Slack) {
            return false;
        }
        Out = QColor::fromRgbF(static_cast<float>(std::clamp(R, 0.0, 1.0)), static_cast<float>(std::clamp(G, 0.0, 1.0)),
                               static_cast<float>(std::clamp(B, 0.0, 1.0)));
        return true;
    }

    /** One tonal palette at a hue and chroma: tone t has lightness 100 - t/10, chroma reduced until in gamut. */
    DynamicColourTheme::Tones MakeTones(const double Hue, const double Chroma) {
        DynamicColourTheme::Tones Out;
        for (const int Tone : DynamicColourTheme::ToneSteps()) {
            const double L = 100.0 - Tone / 10.0;
            QColor Colour;
            for (double C = Chroma; C >= 0.0; C -= 1.0) {
                if (FromLab({L, C * std::cos(Hue), C * std::sin(Hue)}, Colour)) {
                    break;
                }
            }
            if (!Colour.isValid()) {
                const int Grey = static_cast<int>(std::lround(L * 2.55));
                Colour = QColor(Grey, Grey, Grey);
            }
            Out.insert(Tone, Colour);
        }
        return Out;
    }

    double Luminance(const QColor& C) {
        return 0.2126 * ToLinear(C.redF()) + 0.7152 * ToLinear(C.greenF()) + 0.0722 * ToLinear(C.blueF());
    }

    /** `A` and `B` mixed in sRGB (T = 0 gives A). */
    QColor Mix(const QColor& A, const QColor& B, const double T) {
        return QColor::fromRgbF(static_cast<float>(A.redF() + (B.redF() - A.redF()) * T), static_cast<float>(A.greenF() + (B.greenF() - A.greenF()) * T),
                                static_cast<float>(A.blueF() + (B.blueF() - A.blueF()) * T));
    }

    /** `C` with an alpha byte, as #AARRGGBB (or #RRGGBB when opaque). */
    QString Hex(const QColor& C, const int Alpha = 255) {
        QColor Out = C;
        Out.setAlpha(Alpha);
        return Alpha == 255 ? Out.name(QColor::HexRgb) : Out.name(QColor::HexArgb);
    }

    /**
     * The first tone of `Palette`, starting at `Start` and stepping away from `Against`'s
     * lightness, that reaches `Ratio` against `Against`. Invalid when none does.
     */
    QColor FirstPassing(const DynamicColourTheme::Tones& Palette, const int Start, const QColor& Against, const double Ratio, const bool bTowardsLight) {
        const QList<int>& Steps = DynamicColourTheme::ToneSteps();
        int Index = static_cast<int>(Steps.indexOf(Start));
        while (Index >= 0 && Index < Steps.size()) {
            const QColor Candidate = Palette.value(Steps.at(Index));
            if (DynamicColourTheme::Contrast(Candidate, Against) >= Ratio) {
                return Candidate;
            }
            Index += bTowardsLight ? -1 : 1; // the steps run from white (0) to black (1000)
        }
        return {};
    }
} // namespace

const QList<int>& DynamicColourTheme::ToneSteps() {
    static const QList<int> Steps = {0, 10, 50, 100, 200, 300, 400, 500, 600, 700, 800, 900, 1000};
    return Steps;
}

bool DynamicColourTheme::IsComplete(const Palette& In) {
    for (const Tones* Each : {&In.Accent1, &In.Accent2, &In.Neutral1, &In.Neutral2}) {
        for (const int Tone : ToneSteps()) {
            if (!Each->value(Tone).isValid()) {
                return false;
            }
        }
    }
    return true;
}

double DynamicColourTheme::Contrast(const QColor& A, const QColor& B) {
    const double La = Luminance(A), Lb = Luminance(B);
    return (std::max(La, Lb) + 0.05) / (std::min(La, Lb) + 0.05);
}

DynamicColourTheme::Palette DynamicColourTheme::TonesFromSeed(const QColor& Seed) {
    const Lab In = ToLab(Seed.isValid() ? Seed : QColor(0x67, 0x50, 0xa4));
    const double Hue = std::atan2(In.B, In.A);
    const double Chroma = std::hypot(In.A, In.B);
    // Roughly Material's "tonal spot" scheme: a clear primary, a muted secondary, near-grey neutrals.
    return {MakeTones(Hue, std::clamp(Chroma, 24.0, 56.0)), MakeTones(Hue, 16.0), MakeTones(Hue, 4.0), MakeTones(Hue, 8.0)};
}

QJsonObject DynamicColourTheme::Build(const Palette& In, const bool bDark) {
    if (!IsComplete(In)) {
        return {};
    }
    const Tones& A1 = In.Accent1;
    const Tones& N1 = In.Neutral1;
    const Tones& N2 = In.Neutral2;
    // Material 3's surface roles: dark surfaces at lightness ~6/12/17, light ones at ~99/95/92.
    const QColor Background = bDark ? Mix(N1.value(1000), N1.value(900), 0.6) : N1.value(10);
    const QColor Surface = bDark ? Mix(N1.value(900), N1.value(800), 0.2) : N1.value(50);
    const QColor Raised = bDark ? Mix(N1.value(900), N1.value(800), 0.7) : Mix(N1.value(50), N1.value(100), 0.5);
    const QColor Text = bDark ? N1.value(100) : N1.value(900);
    // Secondary text must still read on the raised surface (sheets, the mini player).
    const QColor Secondary = FirstPassing(N2, bDark ? 200 : 700, Raised, 4.5, bDark);
    // The accent is a fill (buttons, the nav indicator) and a text colour on the background.
    const QColor Accent = FirstPassing(A1, bDark ? 200 : 600, Background, 4.5, bDark);
    if (!Secondary.isValid() || !Accent.isValid() || Contrast(Text, Raised) < 4.5) {
        return {};
    }
    const QColor OnLight = A1.value(800), OnDark = A1.value(0);
    const QColor AccentText = Contrast(OnLight, Accent) >= Contrast(OnDark, Accent) ? OnLight : OnDark;
    if (Contrast(AccentText, Accent) < 4.5) {
        return {};
    }
    QJsonObject Colours{
        {"background", Hex(Background)},
        {"surface", Hex(Surface)},
        {"surfaceRaised", Hex(Raised)},
        {"overlay", bDark ? QStringLiteral("#cc000000") : QStringLiteral("#99000000")},
        {"textPrimary", Hex(Text)},
        {"textSecondary", Hex(Secondary)},
        {"textDisabled", Hex(bDark ? N2.value(600) : N2.value(400))},
        {"accent", Hex(Accent)},
        {"accentText", Hex(AccentText)},
        {"divider", Hex(Text, bDark ? 0x26 : 0x1f)},
        {"hover", Hex(Text, bDark ? 0x14 : 0x0f)},
        {"pressed", Hex(Text, bDark ? 0x24 : 0x1f)},
        {"focus", Hex(bDark ? A1.value(100) : A1.value(700))},
        // Material's fixed error and a matching success; not from the wallpaper (they carry meaning).
        {"danger", bDark ? QStringLiteral("#ffb4ab") : QStringLiteral("#ba1a1a")},
        {"success", bDark ? QStringLiteral("#7bd88f") : QStringLiteral("#1e6b35")},
        {"acrylic", Hex(Background, 0xc7)},
        {"acrylicRaised", Hex(Raised, 0xeb)},
        {"hairline", Hex(Text, bDark ? 0x1a : 0x14)},
        {"shadow", bDark ? QStringLiteral("#73000000") : QStringLiteral("#33000000")},
        {"visualizerAcrylic", Hex(Background, 0xb3)},
        {"tooltip", Hex(Raised, bDark ? 0xeb : 0xf2)},
    };
    return {{"name", QStringLiteral("System colours")}, {"author", QStringLiteral("built-in (the system's wallpaper colours)")}, {"colors", Colours}};
}

} // namespace unsignedhx
