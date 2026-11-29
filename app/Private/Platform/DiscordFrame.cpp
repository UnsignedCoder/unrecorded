#include "app/Public/Platform/DiscordFrame.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QJsonArray>
#include <QtEndian>

namespace unsignedhx {

QByteArray DiscordFrame::Encode(const Opcode Code, const QByteArray& Json) {
    QByteArray Out(HeaderSize, '\0');
    qToLittleEndian<std::uint32_t>(static_cast<std::uint32_t>(Code), Out.data());
    qToLittleEndian<std::uint32_t>(static_cast<std::uint32_t>(Json.size()), Out.data() + 4);
    Out.append(Json);
    return Out;
}

Result<void> DiscordFrame::DecodeHeader(const QByteArray& Header, Opcode& OutCode, std::uint32_t& OutLength) {
    if (Header.size() < HeaderSize) {
        return MakeError(ErrorCode::InvalidArgument, "short Discord frame header");
    }
    const std::uint32_t Code = qFromLittleEndian<std::uint32_t>(Header.constData());
    const std::uint32_t Length = qFromLittleEndian<std::uint32_t>(Header.constData() + 4);
    if (Code > static_cast<std::uint32_t>(Opcode::Pong)) {
        return MakeError(ErrorCode::InvalidArgument, "unknown Discord opcode");
    }
    if (Length > MaxPayload) {
        return MakeError(ErrorCode::InvalidArgument, "Discord frame too large");
    }
    OutCode = static_cast<Opcode>(Code);
    OutLength = Length;
    return {};
}

bool DiscordFrame::IsValidClientId(const QString& ClientId) {
    if (ClientId.size() < 17 || ClientId.size() > 20) {
        return false;
    }
    for (const QChar C : ClientId) {
        if (C.unicode() < u'0' || C.unicode() > u'9') {
            return false;
        }
    }
    return true;
}

QByteArray DiscordFrame::HandshakeJson(const QString& ClientId) {
    return QJsonDocument(QJsonObject{{QStringLiteral("v"), 1}, {QStringLiteral("client_id"), ClientId}}).toJson(QJsonDocument::Compact);
}

QString DiscordFrame::FitText(const QString& Text) {
    QString Out = Text.simplified();
    if (Out.size() > MaxTextLength) {
        Out = Out.left(MaxTextLength - 1) + QChar(0x2026);
    }
    return Out.size() < 2 ? QString() : Out;
}

bool DiscordFrame::IsTrustedServer(const DiscordServerIdentity& Server) {
    if (!Server.bSameSession) {
        return false;
    }
    if (Server.Signature != DiscordSignature::Valid && Server.Signature != DiscordSignature::RevocationUnknown) {
        return false;
    }
    return QStringView(Server.SignerOrganization) == TrustedSigner;
}

QString DiscordFrame::EffectiveClientId(const QString& Setting) {
    const QString Own = Setting.trimmed();
    return Own.isEmpty() ? BuiltInClientId.toString() : Own;
}

bool DiscordFrame::IsBuiltInClientId(const QString& ClientId) {
    return QStringView(ClientId) == BuiltInClientId;
}

bool DiscordFrame::IsAllowedArtworkUrl(const QString& Url) {
    if (Url.isEmpty() || Url.size() > MaxImageLength) {
        return false;
    }
    const QUrl Parsed(Url, QUrl::StrictMode);
    if (!Parsed.isValid() || Parsed.scheme() != QLatin1String("https") || !Parsed.userInfo().isEmpty() || Parsed.port() != -1) {
        return false;
    }
    const QString Host = Parsed.host().toLower();
    for (const QLatin1String Allowed : {QLatin1String("googleusercontent.com"), QLatin1String("ytimg.com"), QLatin1String("ggpht.com")}) {
        if (Host == Allowed || Host.endsWith(QLatin1Char('.') + Allowed)) {
            return true;
        }
    }
    return false;
}

bool DiscordFrame::IsValidVideoId(const QString& VideoId) {
    if (VideoId.size() != 11) {
        return false;
    }
    for (const QChar C : VideoId) {
        const char16_t U = C.unicode();
        const bool bOk = (U >= u'a' && U <= u'z') || (U >= u'A' && U <= u'Z') || (U >= u'0' && U <= u'9') || U == u'_' || U == u'-';
        if (!bOk) {
            return false;
        }
    }
    return true;
}

QByteArray DiscordFrame::SetActivityJson(const std::uint32_t ProcessId, const std::optional<DiscordActivity>& Activity, const QString& Nonce, const bool bWithAssets) {
    QJsonObject Args{{QStringLiteral("pid"), static_cast<qint64>(ProcessId)}};
    if (Activity) {
        QJsonObject A{{QStringLiteral("type"), 2}}; // 2 = "Listening to"
        if (const QString Title = FitText(Activity->Title); !Title.isEmpty()) {
            A.insert(QStringLiteral("details"), Title);
        }
        if (const QString Artist = FitText(Activity->Artist); !Artist.isEmpty()) {
            A.insert(QStringLiteral("state"), Artist);
        }
        if (Activity->StartMs > 0) {
            QJsonObject Times{{QStringLiteral("start"), static_cast<qint64>(Activity->StartMs)}};
            if (Activity->EndMs > Activity->StartMs) {
                Times.insert(QStringLiteral("end"), static_cast<qint64>(Activity->EndMs));
            }
            A.insert(QStringLiteral("timestamps"), Times);
        }
        // Images (ADR-0233): the cover as the large image when YouTube gave a usable one, else our
        // logo (only the built-in application has it); the play/pause badge only exists there too.
        QJsonObject Assets;
        if (IsAllowedArtworkUrl(Activity->ArtworkUrl)) {
            Assets.insert(QStringLiteral("large_image"), Activity->ArtworkUrl);
        } else if (bWithAssets) {
            Assets.insert(QStringLiteral("large_image"), LargeImageKey.toString());
        }
        if (Assets.contains(QStringLiteral("large_image"))) {
            const QString Album = FitText(Activity->Album);
            Assets.insert(QStringLiteral("large_text"), Album.isEmpty() ? QStringLiteral("Unrecorded") : Album);
        }
        if (bWithAssets) {
            Assets.insert(QStringLiteral("small_image"), (Activity->bPaused ? PausedImageKey : PlayingImageKey).toString());
            Assets.insert(QStringLiteral("small_text"), Activity->bPaused ? QStringLiteral("Paused") : QStringLiteral("Playing on Unrecorded"));
        }
        if (!Assets.isEmpty()) {
            A.insert(QStringLiteral("assets"), Assets);
        }
        // Buttons (others see them, not you): the track on YouTube Music, and the project page.
        QJsonArray Buttons;
        if (IsValidVideoId(Activity->VideoId)) {
            Buttons.append(QJsonObject{{QStringLiteral("label"), QStringLiteral("Play on YouTube Music")},
                                       {QStringLiteral("url"), QStringLiteral("https://music.youtube.com/watch?v=") + Activity->VideoId}});
        }
        Buttons.append(QJsonObject{{QStringLiteral("label"), QStringLiteral("Get Unrecorded")}, {QStringLiteral("url"), ProjectUrl.toString()}});
        A.insert(QStringLiteral("buttons"), Buttons);
        Args.insert(QStringLiteral("activity"), A);
    }
    // No "activity" key clears the presence.
    const QJsonObject Command{{QStringLiteral("cmd"), QStringLiteral("SET_ACTIVITY")}, {QStringLiteral("args"), Args}, {QStringLiteral("nonce"), Nonce}};
    return QJsonDocument(Command).toJson(QJsonDocument::Compact);
}

} // namespace unsignedhx
