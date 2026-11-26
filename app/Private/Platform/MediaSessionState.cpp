#include "app/Public/Platform/MediaSessionState.h"

#include <algorithm>

namespace unsignedhx {

MediaSessionState MediaSessionState::FromPlayer(const QString& State, const QVariantMap& Track, const qint64 PositionMs, const qint64 DurationMs) {
    MediaSessionState Out;
    Out.VideoId = Track.value(QStringLiteral("videoId")).toString();
    if (Out.VideoId.isEmpty()) {
        return Out; // Closed: nothing loaded
    }
    Out.Title = Track.value(QStringLiteral("title")).toString();
    Out.Artist = Track.value(QStringLiteral("artistsText")).toString();
    Out.Album = Track.value(QStringLiteral("albumName")).toString();
    Out.ArtworkUrl = Track.value(QStringLiteral("thumbnail")).toString();
    Out.DurationMs = std::max<qint64>(0, DurationMs);
    Out.PositionMs = std::clamp<qint64>(PositionMs, 0, Out.DurationMs > 0 ? Out.DurationMs : std::max<qint64>(0, PositionMs));
    if (State == QLatin1String("playing")) {
        Out.PlaybackStatus = Status::Playing;
    } else if (State == QLatin1String("paused")) {
        Out.PlaybackStatus = Status::Paused;
    } else if (State == QLatin1String("loading") || State == QLatin1String("buffering")) {
        Out.PlaybackStatus = Status::Changing;
    } else {
        Out.PlaybackStatus = Status::Stopped; // idle with a restored queue, ended, error, anything new
    }
    return Out;
}

MediaSessionState::Progress MediaSessionState::TaskbarProgress() const {
    if (DurationMs <= 0) {
        return Progress::None;
    }
    switch (PlaybackStatus) {
        case Status::Playing:
        case Status::Changing: return Progress::Normal;
        case Status::Paused: return Progress::Paused;
        case Status::Closed:
        case Status::Stopped: return Progress::None;
    }
    return Progress::None;
}

QString MediaSessionState::Tooltip(const QString& AppName) const {
    if (!HasTrack() || Title.isEmpty()) {
        return AppName.left(MaxTooltip);
    }
    QString Text = Artist.isEmpty() ? Title : QStringLiteral("%1 – %2").arg(Title, Artist);
    if (Text.size() > MaxTooltip) {
        Text = Text.left(MaxTooltip - 1) + QChar(0x2026);
    }
    return Text;
}

} // namespace unsignedhx
