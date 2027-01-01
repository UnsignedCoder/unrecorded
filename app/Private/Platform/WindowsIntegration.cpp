#include "app/Public/Platform/WindowsIntegration.h"

#include <cstdlib>

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QQmlEngine>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/PlayerBridge.h"
#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Platform/DiscordFrame.h"
#include "app/Public/Platform/HotkeyChord.h"
#include "engine/Public/Core/LogCategories.h"

#ifdef Q_OS_WIN
#include <windows.h>

#include "app/Public/Platform/Win/DiscordPresence.h"
#include "app/Public/Platform/Win/GlobalHotkeys.h"
#include "app/Public/Platform/Win/ShellRegistration.h"
#include "app/Public/Platform/Win/SmtcSession.h"
#include "app/Public/Platform/Win/TaskbarButton.h"
#include "app/Public/Platform/Win/TrayIcon.h"
#endif

namespace unsignedhx {

namespace {
    /** Tray menu command ids. */
    enum TrayCommand : std::uint32_t { CmdShowHide = 1, CmdPlayPause, CmdNext, CmdPrevious, CmdQuit };

    /** Where qt_add_qml_module puts our icons. */
    QString IconPath(const char* Name) { return QStringLiteral(":/qt/qml/YtmDesktop/qml/design/icons/%1.svg").arg(QLatin1String(Name)); }

    /** An SVG icon rasterised once at Size px, tinted with Colour. */
    [[maybe_unused]] QImage Rasterise(const char* Name, const int Size, const QColor& Colour) {
        QImageReader Reader(IconPath(Name), "svg");
        Reader.setScaledSize(QSize(Size, Size));
        QImage Image = Reader.read().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        if (Image.isNull()) {
            YTM_LOG(LogPlatform, Warning, "Icon {} didn't load", Name);
            return Image;
        }
        QPainter Painter(&Image);
        Painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        Painter.fillRect(Image.rect(), Colour);
        return Image;
    }

    /**
     * The tray icon: the Unrecorded mark (9.11.2), pre-rendered per size by tools/brand/make_brand.py
     * (small sizes use the simplified two-groove mark). The closest size at or above Size is
     * scaled down; nothing is drawn at runtime.
     */
    [[maybe_unused]] QImage TrayImage(const int Size) {
        int Pick = 64;
        for (const int Candidate : {16, 20, 24, 32, 40, 48, 64}) {
            if (Candidate >= Size) {
                Pick = Candidate;
                break;
            }
        }
        QImage Image(QStringLiteral(":/qt/qml/YtmDesktop/resources/brand/tray-%1.png").arg(Pick));
        if (Image.isNull()) {
            YTM_LOG(LogPlatform, Warning, "Tray icon tray-{}.png didn't load", Pick);
            return Image;
        }
        return Pick == Size ? Image : Image.scaled(Size, Size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    [[maybe_unused]] QString StatusName(const int Status) {
        switch (Status) {
            case 0: return QStringLiteral("off");
            case 1: return QStringLiteral("needsClientId");
            case 2: return QStringLiteral("notRunning");
            case 3: return QStringLiteral("connected");
            default: return QStringLiteral("off");
        }
    }
} // namespace

#ifdef Q_OS_WIN
struct WindowsIntegration::Native {
    /** Owned HICONs (destroyed last). */
    std::vector<HICON> Icons;
    HICON TrayIconHandle = nullptr;
    TaskbarButton::Icons ToolbarIcons;
    std::unique_ptr<SmtcSession> Smtc;
    std::unique_ptr<GlobalHotkeys> Hotkeys;
    std::unique_ptr<TrayIcon> Tray;
    std::unique_ptr<TaskbarButton> Taskbar;
    std::unique_ptr<DiscordPresence> Discord;
    ShellRegistration Registry;

    ~Native() {
        Discord.reset();
        Taskbar.reset();
        Tray.reset();
        Hotkeys.reset();
        Smtc.reset();
        for (HICON Icon : Icons) {
            DestroyIcon(Icon);
        }
    }
};
#else
struct WindowsIntegration::Native {};
#endif

const QStringList& WindowsIntegration::HotkeyActions() {
    static const QStringList Actions{QStringLiteral("play_pause"), QStringLiteral("next"), QStringLiteral("previous"), QStringLiteral("like"),
                                     QStringLiteral("show_hide")};
    return Actions;
}

WindowsIntegration::WindowsIntegration(PlayerBridge* InPlayer, SettingsBridge* InSettings, QObject* Parent)
    : QObject(Parent), Player(InPlayer), SettingsRef(InSettings) {
    for (const QString& Action : HotkeyActions()) {
        HotkeyStatus.insert(Action, QStringLiteral("off"));
    }
    bStartHidden = Launch.bAutostart && Setting("windows.close_to_tray", false).toBool();
    bStartMinimized = Launch.bAutostart && !bStartHidden;
}

WindowsIntegration::~WindowsIntegration() {
    if (bAttached) {
        QCoreApplication::instance()->removeNativeEventFilter(this);
    }
#ifdef Q_OS_WIN
    if (bHoldingAwake) {
        SetThreadExecutionState(ES_CONTINUOUS);
    }
#endif
}

WindowsIntegration* WindowsIntegration::create(QQmlEngine* QmlEngine, QJSEngine* JsEngine) {
    (void)JsEngine;
    PlayerBridge* PlayerRef = QmlEngine ? QmlEngine->singletonInstance<PlayerBridge*>("YtmDesktop", "PlayerBridge") : nullptr;
    SettingsBridge* SettingsBridgeRef = QmlEngine ? QmlEngine->singletonInstance<SettingsBridge*>("YtmDesktop", "AppSettings") : nullptr;
    return new WindowsIntegration(PlayerRef, SettingsBridgeRef);
}

void WindowsIntegration::SetLaunchArguments(const LaunchArguments& Args) { Launch = Args; }

QVariant WindowsIntegration::Setting(const char* Key, const QVariant& Default) const {
    if (!SettingsRef) {
        return Default;
    }
    const QVariant Value = SettingsRef->value(QLatin1String(Key));
    return Value.isValid() ? Value : Default;
}

void WindowsIntegration::BumpStatus() {
    ++Revision;
    emit statusChanged();
}

QByteArray WindowsIntegration::EncodeForward(const LaunchArguments& Args) {
    return QJsonDocument(QJsonArray::fromStringList(Args.ToArgs())).toJson(QJsonDocument::Compact);
}

Result<LaunchArguments> WindowsIntegration::DecodeForward(const QByteArray& Payload) {
    QJsonParseError Error{};
    const QJsonDocument Doc = QJsonDocument::fromJson(Payload, &Error);
    if (Error.error != QJsonParseError::NoError || !Doc.isArray() || Doc.array().size() > 4) {
        return MakeError(ErrorCode::InvalidArgument, "malformed forwarded arguments");
    }
    QStringList Args;
    for (const QJsonValue& Value : Doc.array()) {
        if (!Value.isString()) {
            return MakeError(ErrorCode::InvalidArgument, "malformed forwarded arguments");
        }
        Args << Value.toString();
    }
    return LaunchArguments::Parse(Args);
}

void WindowsIntegration::Attach(QQuickWindow* InWindow) {
    if (bAttached || !InWindow) {
        return;
    }
    bAttached = true;
    Window = InWindow;
    Window->installEventFilter(this);
    QCoreApplication::instance()->installNativeEventFilter(this);
#ifdef Q_OS_WIN
    Win = std::make_unique<Native>();
    BuildIcons();
    const HWND Hwnd = reinterpret_cast<HWND>(Window->winId());
    QPointer<QObject> Self(this);

    // 9.1 SMTC: buttons come in on a WinRT thread.
    SmtcSession::Callbacks Smtc;
    Smtc.Play = [Self, this] { PostToGui(Self, [this] { if (Player && !Player->IsPlaying()) Player->togglePause(); }); };
    Smtc.Pause = [Self, this] { PostToGui(Self, [this] { if (Player && Player->IsPlaying()) Player->togglePause(); }); };
    Smtc.Next = [Self, this] { PostToGui(Self, [this] { if (Player) Player->next(); }); };
    Smtc.Previous = [Self, this] { PostToGui(Self, [this] { if (Player) Player->previous(); }); };
    Smtc.Seek = [Self, this](std::int64_t Ms) { PostToGui(Self, [this, Ms] { if (Player) Player->seek(Ms); }); };
    if (Result<std::unique_ptr<SmtcSession>> Session = SmtcSession::Create(Hwnd, std::move(Smtc)); Session) {
        Win->Smtc = std::move(*Session);
    } else {
        YTM_LOG(LogPlatform, Warning, "SMTC unavailable: {}", Session.error().ToString());
    }

    // 9.2 hotkeys (registered from settings below).
    Win->Hotkeys = std::make_unique<GlobalHotkeys>([this](int Id) {
        if (Id >= 1 && Id <= HotkeyActions().size()) {
            RunAction(HotkeyActions().at(Id - 1));
        }
    });

    // 9.3 tray.
    TrayIcon::Callbacks Tray;
    Tray.Activated = [this] { toggleWindow(); };
    Tray.BuildMenu = [this] {
        const bool bShown = Window && Window->isVisible() && Window->visibility() != QWindow::Minimized;
        const bool bHasTrack = Last.HasTrack();
        return std::vector<TrayIcon::MenuItem>{
            {CmdShowHide, bShown ? L"Hide Unrecorded" : L"Show Unrecorded", false, true},
            {0, {}, false, false},
            {CmdPlayPause, Last.ShowsPause() ? L"Pause" : L"Play", !bHasTrack, false},
            {CmdNext, L"Next", !bHasTrack, false},
            {CmdPrevious, L"Previous", !bHasTrack, false},
            {0, {}, false, false},
            {CmdQuit, L"Quit", false, false},
        };
    };
    Tray.Command = [this](std::uint32_t Command) {
        switch (Command) {
            case CmdShowHide: toggleWindow(); break;
            case CmdPlayPause: RunAction(QStringLiteral("play_pause")); break;
            case CmdNext: RunAction(QStringLiteral("next")); break;
            case CmdPrevious: RunAction(QStringLiteral("previous")); break;
            case CmdQuit: quit(); break;
            default: break;
        }
    };
    Win->Tray = std::make_unique<TrayIcon>(Win->TrayIconHandle, L"Unrecorded", std::move(Tray));

    // 9.4 taskbar.
    Win->Taskbar = std::make_unique<TaskbarButton>(Hwnd, Win->ToolbarIcons);

    // 9.6 Discord (its worker reports status changes on its own thread).
    Win->Discord = std::make_unique<DiscordPresence>([Self, this](DiscordPresence::Status Status) {
        PostToGui(Self, [this, Status] {
            DiscordStatus = StatusName(static_cast<int>(Status));
            BumpStatus();
        });
    });
#endif

    if (Player) {
        connect(Player, &PlayerBridge::changed, this, &WindowsIntegration::OnPlayerChanged);
        connect(Player, &PlayerBridge::trackChanged, this, &WindowsIntegration::OnTrackChanged);
        connect(Player, &PlayerBridge::positionChanged, this, &WindowsIntegration::OnPositionChanged);
    }
    if (SettingsRef) {
        connect(SettingsRef, &SettingsBridge::changed, this, &WindowsIntegration::ApplySettings);
    }
    ApplySettings();
    ApplyRegistrations(false);
    OnTrackChanged();

    // The launch link, once QML's Connections exist (after this event-loop turn).
    if (!Launch.Url.isEmpty()) {
        const QString Url = Launch.Url;
        QTimer::singleShot(0, this, [this, Url] { (void)openLink(Url); });
    }
}

void WindowsIntegration::BuildIcons() {
#ifdef Q_OS_WIN
    const UINT Dpi = GetDpiForSystem();
    const int Small = GetSystemMetricsForDpi(SM_CXSMICON, Dpi);
    auto Make = [this](const QImage& Image) {
        HICON Icon = Image.isNull() ? nullptr : Image.toHICON();
        if (Icon) {
            Win->Icons.push_back(Icon);
        }
        return Icon;
    };
    // Thumbnail toolbar buttons sit on the dark thumbnail flyout: white glyphs.
    Win->ToolbarIcons.Previous = Make(Rasterise("skip-previous", Small, Qt::white));
    Win->ToolbarIcons.Play = Make(Rasterise("play", Small, Qt::white));
    Win->ToolbarIcons.Pause = Make(Rasterise("pause", Small, Qt::white));
    Win->ToolbarIcons.Next = Make(Rasterise("skip-next", Small, Qt::white));
    Win->TrayIconHandle = Make(TrayImage(Small));
#endif
}

void WindowsIntegration::ApplySettings() {
    QVariantMap Now;
    for (const char* Key : {"windows.close_to_tray", "windows.autostart", "windows.prevent_sleep", "windows.track_toasts", "windows.link_protocol", "discord.enabled",
                            "discord.client_id", "hotkeys.play_pause", "hotkeys.next", "hotkeys.previous", "hotkeys.like", "hotkeys.show_hide"}) {
        Now.insert(QLatin1String(Key), Setting(Key, QVariant()));
    }
    if (Now == Applied) {
        return;
    }
    const QVariantMap Before = Applied;
    Applied = Now;
    if (!bAttached) {
        return;
    }
    ApplyHotkeys();
    const bool bRegistrationsChanged = !Before.isEmpty() && (Before.value(QStringLiteral("windows.autostart")) != Now.value(QStringLiteral("windows.autostart")) ||
                                                             Before.value(QStringLiteral("windows.link_protocol")) != Now.value(QStringLiteral("windows.link_protocol")));
    if (bRegistrationsChanged) {
        ApplyRegistrations(true);
    }
#ifdef Q_OS_WIN
    if (Win && Win->Discord) {
        // Empty id = Unrecorded's own application (ADR-0233); a user's own id replaces it.
        Win->Discord->Configure(Now.value(QStringLiteral("discord.enabled")).toBool(),
                                DiscordFrame::EffectiveClientId(Now.value(QStringLiteral("discord.client_id")).toString()));
        PushDiscord();
    }
#endif
    OnPlayerChanged(); // prevent-sleep may have flipped
}

void WindowsIntegration::ApplyHotkeys() {
#ifdef Q_OS_WIN
    if (!Win || !Win->Hotkeys) {
        return;
    }
    for (int I = 0; I < HotkeyActions().size(); ++I) {
        const QString& Action = HotkeyActions().at(I);
        const QString Text = Applied.value(QStringLiteral("hotkeys.") + Action).toString();
        QString Status = QStringLiteral("off");
        if (Text.trimmed().isEmpty()) {
            Win->Hotkeys->Unregister(I + 1);
        } else if (Result<HotkeyChord> Chord = HotkeyChord::Parse(Text); !Chord) {
            Win->Hotkeys->Unregister(I + 1);
            Status = QStringLiteral("invalid");
        } else {
            std::uint32_t Error = 0;
            if (Win->Hotkeys->Register(I + 1, Chord->Modifiers, Chord->VirtualKey, Error)) {
                Status = QStringLiteral("active");
            } else {
                Status = QStringLiteral("conflict");
                YTM_LOG(LogPlatform, Info, "Hotkey {} for {} is taken ({})", Chord->ToString().toStdString(), Action.toStdString(), Error);
            }
        }
        HotkeyStatus.insert(Action, Status);
    }
    BumpStatus();
#endif
}

void WindowsIntegration::RefreshRegistrationState() {
#ifdef Q_OS_WIN
    if (!Win) {
        return;
    }
    const QString Expected = LaunchArguments::ProtocolCommand(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()));
    const std::optional<std::wstring> Command = Win->Registry.GetProtocolCommand();
    bProtocolRegistered = Command.has_value();
    bProtocolElsewhere = Command && QString::fromStdWString(*Command).compare(Expected, Qt::CaseInsensitive) != 0;
    bAutostartRegistered = Win->Registry.GetAutostartCommand().has_value();
    BumpStatus();
#endif
}

void WindowsIntegration::ApplyRegistrations(const bool bFromUserChange) {
#ifdef Q_OS_WIN
    if (!Win) {
        return;
    }
    const std::wstring Exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    const bool bProtocolWanted = Applied.value(QStringLiteral("windows.link_protocol")).toBool();
    const bool bAutostartWanted = Applied.value(QStringLiteral("windows.autostart")).toBool();
    RefreshRegistrationState();
    // Startup only (re)writes what the user turned on (e.g. the exe moved); removal happens when
    // the user turns an option off, so another copy's registration isn't deleted behind their back.
    if (bProtocolWanted && (!bProtocolRegistered || bProtocolElsewhere)) {
        if (Result<void> Done = Win->Registry.RegisterProtocol(Exe); !Done) {
            YTM_LOG(LogPlatform, Warning, "Couldn't register unrecorded://: {}", Done.error().ToString());
            EmitToast(tr("Couldn't register unrecorded:// links"));
        }
    } else if (!bProtocolWanted && bFromUserChange && bProtocolRegistered) {
        (void)Win->Registry.UnregisterProtocol();
    }
    const std::optional<std::wstring> Run = Win->Registry.GetAutostartCommand();
    const std::wstring WantedRun = LaunchArguments::AutostartCommand(QString::fromStdWString(Exe)).toStdWString();
    if (bAutostartWanted && Run != WantedRun) {
        if (Result<void> Done = Win->Registry.EnableAutostart(Exe); !Done) {
            YTM_LOG(LogPlatform, Warning, "Couldn't enable autostart: {}", Done.error().ToString());
            EmitToast(tr("Couldn't turn on start with Windows"));
        }
    } else if (!bAutostartWanted && bFromUserChange && Run) {
        (void)Win->Registry.DisableAutostart();
    }
    RefreshRegistrationState();
#else
    (void)bFromUserChange;
#endif
}

void WindowsIntegration::unregisterProtocol() {
#ifdef Q_OS_WIN
    if (!Win) {
        return;
    }
    if (Result<void> Done = Win->Registry.UnregisterProtocol(); !Done) {
        EmitToast(tr("Couldn't remove the unrecorded:// registration"));
    }
    if (SettingsRef && Setting("windows.link_protocol", false).toBool()) {
        (void)SettingsRef->setValue(QStringLiteral("windows.link_protocol"), false);
    }
    RefreshRegistrationState();
#endif
}

void WindowsIntegration::OnTrackChanged() {
    if (!Player) {
        return;
    }
    const MediaSessionState Now = MediaSessionState::FromPlayer(Player->GetState(), Player->GetTrack(), Player->GetPosition(), Player->GetDuration());
    const bool bNewTrack = Now.VideoId != Last.VideoId;
#ifdef Q_OS_WIN
    if (Win && Win->Smtc && bNewTrack) {
        Win->Smtc->SetMetadata({Now.Title.toStdWString(), Now.Artist.toStdWString(), Now.Album.toStdWString()});
        if (!Now.ArtworkUrl.isEmpty()) {
            FetchArtwork(Now.ArtworkUrl, Now.VideoId);
        }
    }
    // Track-change notification: only while something plays and the window isn't in front.
    if (Win && Win->Tray && bNewTrack && !Last.VideoId.isEmpty() && Now.HasTrack() && Setting("windows.track_toasts", false).toBool() &&
        (Now.PlaybackStatus == MediaSessionState::Status::Playing || Now.PlaybackStatus == MediaSessionState::Status::Changing) &&
        !(Window && Window->isActive())) {
        Win->Tray->ShowMessage(Now.Title.toStdWString(), Now.Artist.toStdWString());
    }
#endif
    if (bNewTrack) {
        Last.VideoId.clear(); // forces OnPlayerChanged to push everything
    }
    OnPlayerChanged();
}

void WindowsIntegration::FetchArtwork(const QString& Url, const QString& VideoId) {
    Engine* E = AppContext::GetEngine();
    if (!E) {
        return;
    }
    QPointer<QObject> Self(this);
    E->GetThumbnail(S(Url), 300, [this, Self, VideoId](Result<std::string> Bytes) {
        if (!Bytes || Bytes->empty()) {
            return;
        }
        // Decode our way (jpeg/png/webp only, size caps), re-encode as PNG: Windows' own image
        // decoders (in the shell's process) only ever see an image we produced.
        const QImage Image = DecodeImage(QByteArray::fromStdString(*Bytes), QSize(300, 300));
        if (Image.isNull()) {
            return;
        }
        QByteArray Png;
        QBuffer Out(&Png);
        Out.open(QIODevice::WriteOnly);
        Image.save(&Out, "PNG");
        PostToGui(Self, [this, VideoId, Png] {
#ifdef Q_OS_WIN
            if (Win && Win->Smtc && Player && Player->GetVideoId() == VideoId) {
                Win->Smtc->SetArtwork(Png.toStdString());
            }
#else
            (void)this;
            (void)VideoId;
            (void)Png;
#endif
        });
    });
}

void WindowsIntegration::OnPlayerChanged() {
    if (!Player || !bAttached) {
        return;
    }
    const MediaSessionState Now = MediaSessionState::FromPlayer(Player->GetState(), Player->GetTrack(), Player->GetPosition(), Player->GetDuration());
    const bool bStatusChanged = Now.PlaybackStatus != Last.PlaybackStatus || Now.VideoId != Last.VideoId || Now.DurationMs != Last.DurationMs;
    Last = Now;
#ifdef Q_OS_WIN
    if (!Win) {
        return;
    }
    if (bStatusChanged) {
        if (Win->Smtc) {
            Win->Smtc->SetStatus(static_cast<int>(Now.PlaybackStatus));
            Win->Smtc->SetTimeline(Now.PositionMs, Now.DurationMs);
        }
        if (Win->Taskbar) {
            Win->Taskbar->SetPlaying(Now.ShowsPause(), Now.HasTrack());
        }
        LastTimelinePush = QDateTime::currentMSecsSinceEpoch();
        LastPushedPosition = Now.PositionMs;
        PushDiscord();
    }
    if (Win->Taskbar) {
        const auto Look = Now.TaskbarProgress();
        Win->Taskbar->SetProgress(Look == MediaSessionState::Progress::Normal   ? TaskbarButton::ProgressState::Normal
                                  : Look == MediaSessionState::Progress::Paused ? TaskbarButton::ProgressState::Paused
                                                                                : TaskbarButton::ProgressState::None,
                                  static_cast<std::uint64_t>(Now.PositionMs), static_cast<std::uint64_t>(Now.DurationMs));
    }
    if (Win->Tray) {
        Win->Tray->SetTooltip(Now.Tooltip(QStringLiteral("Unrecorded")).toStdWString());
    }
    // 9.6: system (not display) awake only while audio actually plays.
    const bool bWantAwake = Now.IsPlaying() && Setting("windows.prevent_sleep", true).toBool();
    if (bWantAwake != bHoldingAwake) {
        SetThreadExecutionState(bWantAwake ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
        bHoldingAwake = bWantAwake;
        YTM_LOG(LogPlatform, Debug, "Keep-awake {}", bWantAwake ? "on" : "off");
    }
#else
    (void)bStatusChanged;
#endif
}

void WindowsIntegration::OnPositionChanged() {
    if (!Player || !bAttached) {
        return;
    }
    const qint64 Now = QDateTime::currentMSecsSinceEpoch();
    const qint64 Position = Player->GetPosition();
    const qint64 Expected = LastPushedPosition + (Last.IsPlaying() ? Now - LastTimelinePush : 0);
    const bool bJumped = std::abs(Position - Expected) > 2000; // a seek (ours or from the overlay)
    if (!bJumped && Now - LastTimelinePush < 1000) {
        return;
    }
    LastTimelinePush = Now;
    LastPushedPosition = Position;
    Last.PositionMs = Position;
#ifdef Q_OS_WIN
    if (Win && Win->Smtc) {
        Win->Smtc->SetTimeline(Position, Player->GetDuration());
    }
#endif
    OnPlayerChanged();
    if (bJumped) {
        PushDiscord();
    }
}

void WindowsIntegration::PushDiscord() {
#ifdef Q_OS_WIN
    if (!Win || !Win->Discord) {
        return;
    }
    if (!Last.HasTrack() || Last.PlaybackStatus == MediaSessionState::Status::Stopped) {
        Win->Discord->SetActivity(std::nullopt);
        return;
    }
    DiscordActivity Activity;
    Activity.Title = Last.Title;
    Activity.Artist = Last.Artist;
    Activity.Album = Last.Album;
    Activity.ArtworkUrl = Last.ArtworkUrl;
    Activity.VideoId = Last.VideoId;
    Activity.bPaused = !Last.IsPlaying();
    if (Last.IsPlaying()) {
        // Rounded to seconds so the ~1 Hz position jitter doesn't look like a new activity.
        const qint64 Start = (QDateTime::currentMSecsSinceEpoch() - Last.PositionMs) / 1000 * 1000;
        Activity.StartMs = Start;
        Activity.EndMs = Last.DurationMs > 0 ? Start + Last.DurationMs : 0;
    }
    Win->Discord->SetActivity(Activity);
#endif
}

bool WindowsIntegration::openLink(const QString& Text) {
    if (!LinkRouter::LooksLikeLink(Text)) {
        return false;
    }
    Result<LinkTarget> Target = LinkRouter::Parse(Text);
    if (!Target) {
        YTM_LOG(LogPlatform, Info, "Refused a link: {}", Target.error().Message); // the reason, never the link
        EmitToast(tr("Unrecorded can't open that link"));
        return true;
    }
    Route(*Target);
    return true;
}

void WindowsIntegration::routesReady() {
    if (bRoutesReady) {
        return;
    }
    bRoutesReady = true;
    const QList<QPair<QString, QVariantMap>> Pending = std::exchange(PendingRoutes, {});
    for (const auto& [Page, Props] : Pending) {
        if (Page.isEmpty()) {
            emit toast(Props.value(QStringLiteral("message")).toString());
        } else {
            emit openRoute(Page, Props);
        }
    }
}

void WindowsIntegration::EmitRoute(const QString& Page, const QVariantMap& Props) {
    if (!bRoutesReady) {
        PendingRoutes.push_back({Page, Props});
        return;
    }
    emit openRoute(Page, Props);
}

void WindowsIntegration::EmitToast(const QString& Message) {
    if (!bRoutesReady) {
        PendingRoutes.push_back({QString(), QVariantMap{{QStringLiteral("message"), Message}}});
        return;
    }
    emit toast(Message);
}

void WindowsIntegration::Route(const LinkTarget& Target) {
    YTM_LOG(LogPlatform, Info, "Opening a {} link", Target.KindName().toStdString());
    switch (Target.Type) {
        case LinkTarget::Kind::Jam:
            // Opens the Jam page with the link filled in; joining is the user's click (10.7.1).
            EmitRoute(QStringLiteral("jam"), QVariantMap{{QStringLiteral("joinToken"), Target.JamToken}});
            return;
        case LinkTarget::Kind::Play: {
            Engine* E = AppContext::GetEngine();
            if (!E) {
                return;
            }
            QPointer<QObject> Self(this);
            auto Done = [this, Self](Result<void> R) {
                if (!R) {
                    PostToGui(Self, [this] { EmitToast(tr("Couldn't play that link")); });
                }
            };
            if (!Target.PlaylistId.isEmpty()) {
                E->PlayWatchPlaylist(S(Target.PlaylistId), S(Target.VideoId), Done);
            } else {
                E->PlayRadio(S(Target.VideoId), Done);
            }
            return;
        }
        case LinkTarget::Kind::Playlist:
        case LinkTarget::Kind::Album:
        case LinkTarget::Kind::Artist:
        case LinkTarget::Kind::Browse: {
            const QVariantMap RouteMap = Target.ToRoute();
            EmitRoute(RouteMap.value(QStringLiteral("page")).toString(), RouteMap.value(QStringLiteral("props")).toMap());
            return;
        }
    }
}

void WindowsIntegration::ReceiveForwarded(const QByteArray& Payload) {
    QPointer<QObject> Self(this);
    PostToGui(Self, [this, Payload] {
        Result<LaunchArguments> Args = DecodeForward(Payload);
        showWindow();
        if (!Args) {
            YTM_LOG(LogPlatform, Warning, "Refused a forwarded command line: {}", Args.error().Message);
            return;
        }
        if (!Args->Url.isEmpty()) {
            (void)openLink(Args->Url);
        }
    });
}

QString WindowsIntegration::hotkeyStatus(const QString& Action) const { return HotkeyStatus.value(Action, QStringLiteral("off")); }

QVariantMap WindowsIntegration::chordFromKey(const int Key, const int Modifiers) const {
    Result<HotkeyChord> Chord = HotkeyChord::FromQtKey(Key, Modifiers);
    if (!Chord) {
        return {{QStringLiteral("chord"), QString()}, {QStringLiteral("error"), Q(Chord.error().Message)}};
    }
    return {{QStringLiteral("chord"), Chord->ToString()}, {QStringLiteral("error"), QString()}};
}

void WindowsIntegration::showNotice(const QString& Title, const QString& Text) {
#ifdef Q_OS_WIN
    if (Win && Win->Tray) {
        Win->Tray->ShowMessage(Title.left(63).toStdWString(), Text.left(255).toStdWString());
    }
#else
    Q_UNUSED(Title);
    Q_UNUSED(Text);
#endif
}

void WindowsIntegration::showWindow() {
    if (!Window) {
        return;
    }
    if (Window->visibility() == QWindow::Minimized || !Window->isVisible()) {
        Window->showNormal();
    }
    Window->raise();
    Window->requestActivate();
#ifdef Q_OS_WIN
    SetForegroundWindow(reinterpret_cast<HWND>(Window->winId()));
#endif
}

void WindowsIntegration::toggleWindow() {
    if (!Window) {
        return;
    }
    if (Window->isVisible() && Window->visibility() != QWindow::Minimized) {
        Window->hide();
        return;
    }
    showWindow();
}

void WindowsIntegration::quit() {
    bQuitting = true;
    QCoreApplication::quit();
}

void WindowsIntegration::RunAction(const QString& Action) {
    if (Action == QLatin1String("show_hide")) {
        toggleWindow();
        return;
    }
    if (!Player) {
        return;
    }
    if (Action == QLatin1String("play_pause")) {
        Player->togglePause();
    } else if (Action == QLatin1String("next")) {
        Player->next();
    } else if (Action == QLatin1String("previous")) {
        Player->previous();
    } else if (Action == QLatin1String("like")) {
        Player->toggleLike();
    }
}

bool WindowsIntegration::eventFilter(QObject* Watched, QEvent* Event) {
    if (Watched == Window && Event->type() == QEvent::Close && !bQuitting && Setting("windows.close_to_tray", false).toBool()) {
#ifdef Q_OS_WIN
        if (Win && Win->Tray && Win->Tray->IsVisible()) {
            Event->ignore();
            Window->hide();
            if (!bTrayNoteShown) {
                bTrayNoteShown = true;
                Win->Tray->ShowMessage(L"Unrecorded is still running", L"It keeps playing in the notification area. Right-click the icon to quit.");
            }
            return true;
        }
#endif
    }
    return QObject::eventFilter(Watched, Event);
}

bool WindowsIntegration::nativeEventFilter(const QByteArray& EventType, void* Message, qintptr* Result) {
#ifdef Q_OS_WIN
    // Qt calls filters twice for posted messages: from the dispatcher (Result null) and from the
    // window procedure. Act once, in the window procedure (see WindowChrome's crash note).
    if (EventType != "windows_generic_MSG" || !Result || !Win || !Win->Taskbar || !Window) {
        return false;
    }
    const MSG* Msg = static_cast<const MSG*>(Message);
    if (const std::optional<TaskbarButton::Button> Clicked = Win->Taskbar->HandleMessage(Msg->hwnd, Msg->message, Msg->wParam)) {
        switch (*Clicked) {
            case TaskbarButton::Button::Previous: RunAction(QStringLiteral("previous")); break;
            case TaskbarButton::Button::PlayPause: RunAction(QStringLiteral("play_pause")); break;
            case TaskbarButton::Button::Next: RunAction(QStringLiteral("next")); break;
        }
        *Result = 0;
        return true;
    }
#else
    (void)EventType;
    (void)Message;
    (void)Result;
#endif
    return false;
}

} // namespace unsignedhx
