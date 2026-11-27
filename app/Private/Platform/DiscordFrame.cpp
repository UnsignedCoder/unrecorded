#include "app/Public/Platform/DiscordFrame.h"

#include <QJsonDocument>
#include <QJsonObject>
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

QByteArray DiscordFrame::SetActivityJson(const std::uint32_t ProcessId, const std::optional<DiscordActivity>& Activity, const QString& Nonce) {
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
        Args.insert(QStringLiteral("activity"), A);
    }
    // No "activity" key clears the presence.
    const QJsonObject Command{{QStringLiteral("cmd"), QStringLiteral("SET_ACTIVITY")}, {QStringLiteral("args"), Args}, {QStringLiteral("nonce"), Nonce}};
    return QJsonDocument(Command).toJson(QJsonDocument::Compact);
}

} // namespace unsignedhx
