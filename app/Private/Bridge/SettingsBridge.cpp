#include "app/Public/Bridge/SettingsBridge.h"

#ifndef Q_OS_ANDROID
#include "app/Public/Bridge/MigrationBridge.h"
#endif

#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QThreadPool>
#include <QUrl>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Platform/MobilePlatform.h"
#include "app/Public/Platform/DiscordFrame.h"
#include "app/Public/Platform/HotkeyChord.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Jam/JamLink.h"
#include "engine/Public/Jam/JamServers.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/Diagnostics/DiagnosticBundle.h"

namespace unsignedhx {

namespace {
    constexpr const char* LogLevelsPrefix = "logs.levels.";

    const QStringList& LevelNames() {
        static const QStringList Names{QStringLiteral("trace"), QStringLiteral("debug"), QStringLiteral("info"),
                                       QStringLiteral("warning"), QStringLiteral("error"), QStringLiteral("critical")};
        return Names;
    }

    bool IsHex(const QString& Text) {
        for (const QChar C : Text) {
            const char16_t U = C.unicode();
            if (!((U >= '0' && U <= '9') || (U >= 'a' && U <= 'f') || (U >= 'A' && U <= 'F'))) {
                return false;
            }
        }
        return true;
    }

    bool IsKnownCategory(const QString& Name) {
        for (const std::string& Known : Logger::GetLogger().GetCategoryNames()) {
            if (Name == Q(Known)) {
                return true;
            }
        }
        return false;
    }

    QVariant ReadSpec(const Settings& Store, const SettingsBridge::Spec& Spec) {
        switch (Spec.Type) {
            case SettingsBridge::Spec::Kind::Bool: return Store.Get<bool>(Spec.Key, Spec.Default.toBool());
            case SettingsBridge::Spec::Kind::Int: return Store.Get<int>(Spec.Key, Spec.Default.toInt());
            case SettingsBridge::Spec::Kind::String: return Q(Store.Get<std::string>(Spec.Key, S(Spec.Default.toString())));
        }
        return Spec.Default;
    }

    /** A stored value that fails its spec (hand-edited file) reads as the default. */
    QVariant Sanitised(const SettingsBridge::Spec& Spec, QVariant Stored) {
        if (Spec.Type == SettingsBridge::Spec::Kind::Int && (Stored.toInt() < Spec.Min || Stored.toInt() > Spec.Max)) {
            return Spec.Default;
        }
        if (!Spec.Choices.isEmpty() && !Spec.Choices.contains(Stored.toString())) {
            return Spec.Default;
        }
        return Stored;
    }
} // namespace

const std::vector<SettingsBridge::Spec>& SettingsBridge::Specs() {
    using K = Spec::Kind;
    static const std::vector<Spec> All{
        // Live since v22 (Engine::SetNetworkPolicy): new streams use it, the track playing keeps its own.
        {"playback.quality", K::String, QStringLiteral("auto"), 0, 0, {QStringLiteral("auto"), QStringLiteral("normal"), QStringLiteral("low")}},
        // TODO: the native engine decodes AAC only today; an "opus" preference takes effect once StreamResolver picks Opus itags.
        {"playback.codec", K::String, QStringLiteral("auto"), 0, 0, {QStringLiteral("auto"), QStringLiteral("aac"), QStringLiteral("opus")}, true},
        {"playback.normalize", K::Bool, true},
        {"playback.crossfade_seconds", K::Int, 0, 0, 12},
        // Live (ADR-0247): Engine::SetGapless. Native player only, off during a Jam.
        {"playback.gapless", K::Bool, true},
        {"playback.output_device", K::String, QString(), 0, 0, {}, false}, // live since 7.1.4 (Engine::SetOutputDevice)
        {"playback.exclusive", K::Bool, false, 0, 0, {}, true},
        {"cache.max_mb", K::Int, 2048, 256, 102400},
        {"library.sync_interval_minutes", K::Int, 60, 0, 1440,
         {QStringLiteral("0"), QStringLiteral("15"), QStringLiteral("30"), QStringLiteral("60"), QStringLiteral("180"), QStringLiteral("360"), QStringLiteral("1440")}},
        {"startup.page", K::String, QStringLiteral("home"), 0, 0, {QStringLiteral("home"), QStringLiteral("explore"), QStringLiteral("library")}},
        // The tab the Library page opens on, every time it opens.
        {"library.default_tab", K::String, QStringLiteral("playlists"), 0, 0,
         {QStringLiteral("playlists"), QStringLiteral("songs"), QStringLiteral("albums"), QStringLiteral("artists"), QStringLiteral("subscriptions")}},
        // The phone Library's card layout (14.6.3, ADR-0308): rows or a grid of cards.
        {"library.layout", K::String, QStringLiteral("list"), 0, 0, {QStringLiteral("list"), QStringLiteral("grid")}},
        // Share card choices remembered between sessions (2026-11-28): the mark and the story frame.
        {"share.mark", K::String, QStringLiteral("text"), 0, 0, {QStringLiteral("off"), QStringLiteral("text"), QStringLiteral("icon"), QStringLiteral("both")}},
        {"share.story", K::Bool, true},
        // ADR-0186: "auto" (lowest latency), a built-in server id, or "custom" (jam.server_url). Absent ("")
        // means custom when a URL is set (installs from before the built-in servers), else auto.
        {"jam.server", K::String, QString(), 0, 0, {QStringLiteral("auto"), QStringLiteral("eu-1"), QStringLiteral("us-1"), QStringLiteral("custom")}},
        {"jam.server_url", K::String, QString()},
        // ADR-0190: optional pinned identity key(s) for the custom server (current and next,
        // base64url, comma separated). Empty: the custom server is unverified (TLS only).
        {"jam.server_key", K::String, QString()},
        // ADR-0192: the user's own Spotify app (developer dashboard) and the loopback port its
        // redirect URI names (http://127.0.0.1:<port>/callback). The client id is public, not a secret.
        {"migration.spotify_client_id", K::String, QString()},
        {"migration.spotify_port", K::Int, 43821, 1024, 65535},
        // Unrecorded Connect (plan 10.10): this device's name in the user's group (empty: the PC name).
        {"connect.device_name", K::String, QString()},
        // ADR-0038: a playlist page's search with no match goes on to a YouTube Music search by itself.
        {"search.playlistFallbackToGlobal", K::Bool, false},
        // Phase 9 Windows integration (WindowsIntegration applies these live). Everything off by
        // default except keeping the PC awake while audio plays.
        {"windows.close_to_tray", K::Bool, false},
        {"windows.autostart", K::Bool, false},
        {"windows.prevent_sleep", K::Bool, true},
        {"windows.track_toasts", K::Bool, false},
        {"windows.link_protocol", K::Bool, false},
        {"discord.enabled", K::Bool, false},
        {"discord.client_id", K::String, QString()}, // empty = Unrecorded's own application; or the user's own id (ADR-0050, ADR-0233)
        {"hotkeys.play_pause", K::String, QString()},
        {"hotkeys.next", K::String, QString()},
        {"hotkeys.previous", K::String, QString()},
        {"hotkeys.like", K::String, QString()},
        {"hotkeys.show_hide", K::String, QString()},
        {"lyrics.lrclib", K::Bool, true}, // 8.1.2: LRCLIB lookups (title and artist go to lrclib.net)
        // 9.10.3: daily check against GitHub Releases (notify only, nothing is downloaded; ADR-0081).
        {"updates.check", K::Bool, true},
        // 13.3/13.6: AI access (off by default) and the AI privacy switches (AI_AND_MCP §2, ADR-0113).
        {"ai.mcp_enabled", K::Bool, false},
        {"ai.no_training", K::Bool, true},
        {"ai.exclude_from_stats", K::Bool, false},
        {"ai.share_playlist_names", K::Bool, false},
        // 8.4.5: lyrics text size (the lyrics view's text-size button).
        {"lyrics.font_size", K::String, QStringLiteral("medium"), 0, 0, {QStringLiteral("small"), QStringLiteral("medium"), QStringLiteral("large")}},
        // ADR-0150: animation speed and the switch that turns every animation off (Theme applies both live).
        {"ui.motion.speed", K::String, QStringLiteral("normal"), 0, 0, {QStringLiteral("fast"), QStringLiteral("normal"), QStringLiteral("relaxed")}},
        {"ui.motion.enabled", K::Bool, true},
        {"ui.tooltip_delay_ms", K::Int, 700, 0, 3000},
        // ADR-0152: the icon-only sidebar is the default; the toggle expands it.
        {"ui.sidebar.compact", K::Bool, true},
        // UI polish 2026-11-27 (ADR-0161): the visualizer background. On by default; the layer
        // and the engine's audio tap run only while it is on screen.
        {"visualizer.enabled", K::Bool, true},
        {"visualizer.style", K::String, QStringLiteral("aurora"), 0, 0,
         {QStringLiteral("aurora"), QStringLiteral("bars"), QStringLiteral("radial"), QStringLiteral("waves")}},
        {"visualizer.intensity", K::Int, 70, 0, 100},
        // What full-screen surfaces (Now Playing, full-screen lyrics) draw behind themselves.
        {"visualizer.fullscreen_background", K::String, QStringLiteral("visualizer"), 0, 0, {QStringLiteral("visualizer"), QStringLiteral("cover")}},
        // The phone (14.6.6, MOBILE_UX.md "Network-aware quality", ADR-0263, ADR-0318). The engine's
        // network policy (14.7.1, Engine API v22, ADR-0342) applies them live (NetworkPolicyFrom).
        // `playback.quality` above is the Wi-Fi (unmetered) quality; mobile "auto" = same as Wi-Fi.
        {"network.mobile_quality", K::String, QStringLiteral("normal"), 0, 0,
         {QStringLiteral("low"), QStringLiteral("normal"), QStringLiteral("high"), QStringLiteral("auto")}},
        {"network.mobile_prefetch", K::Bool, false},
        {"downloads.wifi_only", K::Bool, true},
        {"downloads.quality", K::String, QStringLiteral("normal"), 0, 0, {QStringLiteral("normal"), QStringLiteral("high")}},
        // Settings > Haptics (MOBILE_UX.md "Haptics"): applied live to MobilePlatform.
        {"mobile.haptics", K::Bool, true},
        // The phone's first-run flow (14.5.7, ADR-0329) was finished or skipped: it isn't shown again.
        {"mobile.first_run_done", K::Bool, false},
    };
    return All;
}

const SettingsBridge::Spec* SettingsBridge::Find(const QString& Key) {
    for (const Spec& S : Specs()) {
        if (Key == QLatin1String(S.Key)) {
            return &S;
        }
    }
    return nullptr;
}

QString SettingsBridge::ValidateJamServerUrl(const QString& Url) {
    if (Url.isEmpty()) {
        return {};
    }
    if (Url.size() > 2048) {
        return tr("That URL is too long");
    }
    for (const QChar C : Url) {
        if (C.isSpace() || C.category() == QChar::Other_Control) {
            return tr("A URL can't contain spaces");
        }
    }
    const QUrl Parsed(Url, QUrl::StrictMode);
    if (!Parsed.isValid()) {
        return tr("That isn't a valid URL");
    }
    // Plain http/ws only for a server on this PC (development and tests, ADR-0072).
    const bool bLoopback = Parsed.host() == QLatin1String("localhost") || Parsed.host() == QLatin1String("127.0.0.1") || Parsed.host() == QLatin1String("::1");
    const bool bPlainOk = bLoopback && (Parsed.scheme() == QLatin1String("http") || Parsed.scheme() == QLatin1String("ws"));
    if (Parsed.scheme() != QLatin1String("https") && Parsed.scheme() != QLatin1String("wss") && !bPlainOk) {
        return tr("Use an https:// or wss:// address");
    }
    if (Parsed.host().isEmpty()) {
        return tr("The URL needs a server name");
    }
    if (!Parsed.userInfo().isEmpty()) {
        return tr("Don't put a user name or password in the URL");
    }
    if (Parsed.hasFragment()) {
        return tr("The URL can't have a # part");
    }
    // The engine's own check is what the Jam client applies when it connects (no query, safe path).
    if (Result<JamServerAddress> Engine = JamLink::ParseServerUrl(S(Url)); !Engine) {
        return Q(Engine.error().Message);
    }
    return {};
}

namespace {
    AudioQuality ParseQuality(const QString& Text) {
        if (Text == QLatin1String("normal")) {
            return AudioQuality::Normal;
        }
        if (Text == QLatin1String("low")) {
            return AudioQuality::Low;
        }
        if (Text == QLatin1String("high")) {
            return AudioQuality::High;
        }
        return AudioQuality::Auto;
    }
} // namespace

bool SettingsBridge::IsPhoneBuild() {
#ifdef Q_OS_ANDROID
    return true;
#else
    return false;
#endif
}

NetworkPolicySettings SettingsBridge::NetworkPolicyFrom(const QString& WifiQuality, const QString& MobileQuality, const bool bMobilePrefetch,
                                                        const bool bWifiOnly, const QString& DownloadQuality, const bool bPhone) {
    NetworkPolicySettings Out;
    Out.UnmeteredQuality = ParseQuality(WifiQuality);
    // "auto" on mobile data is "Same as on Wi-Fi" in Settings, not a quality of its own.
    Out.MeteredQuality = MobileQuality == QLatin1String("auto") ? Out.UnmeteredQuality : ParseQuality(MobileQuality);
    Out.bMeteredPrefetch = bMobilePrefetch;
    Out.bDownloadsUnmeteredOnly = bWifiOnly;
    if (bPhone) {
        Out.DownloadQuality = DownloadQuality == QLatin1String("high") ? AudioQuality::High : AudioQuality::Normal;
    }
    return Out;
}

void SettingsBridge::ApplyToEngineOptions(const Settings& Store, EngineOptions& Options) {
    const auto Read = [&Store](const char* Key) { return Sanitised(*Find(QLatin1String(Key)), ReadSpec(Store, *Find(QLatin1String(Key)))); };
    const NetworkPolicySettings Policy =
        NetworkPolicyFrom(Read("playback.quality").toString(), Read("network.mobile_quality").toString(), Read("network.mobile_prefetch").toBool(),
                          Read("downloads.wifi_only").toBool(), Read("downloads.quality").toString(), IsPhoneBuild());
    Options.Quality = Policy.UnmeteredQuality;
    Options.MeteredQuality = Policy.MeteredQuality;
    Options.bMeteredPrefetch = Policy.bMeteredPrefetch;
    Options.bDownloadsUnmeteredOnly = Policy.bDownloadsUnmeteredOnly;
    Options.DownloadQuality = Policy.DownloadQuality;
    Options.bExclusiveAudio = Store.Get<bool>("playback.exclusive", false);
    Options.bNormalizeLoudness = Store.Get<bool>("playback.normalize", true);
    Options.CrossfadeSeconds = std::clamp(Store.Get<int>("playback.crossfade_seconds", 0), 0, 12);
    Options.bGapless = Store.Get<bool>("playback.gapless", true);
    Options.bLyricsLrclib = Store.Get<bool>("lyrics.lrclib", true);
    // v8: the engine runs the periodic sync; the same allowlist as the Settings page (0 or 15..1440).
    Options.LibrarySyncIntervalMinutes = Sanitised(*Find(QStringLiteral("library.sync_interval_minutes")),
                                                   ReadSpec(Store, *Find(QStringLiteral("library.sync_interval_minutes"))))
                                             .toInt();
    const QString Device = Q(Store.Get<std::string>("playback.output_device", ""));
    Options.OutputDeviceId = Device.size() <= 1024 && IsHex(Device) ? S(Device) : std::string();
    const int CacheMb = std::clamp(Store.Get<int>("cache.max_mb", 2048), 256, 102400);
    Options.AudioCacheBytes = static_cast<std::uint64_t>(CacheMb) * 1024 * 1024;
    // 1.7.3: the remembered identity. Written by EngineBridge::PersistIdentity, never by QML (not in Specs()).
    // The engine validates both again (AccountIdentity::Make) and re-checks them against the session.
    Options.AuthUser = std::clamp(Store.Get<int>("account.auth_user", 0), 0, AccountIdentity::MaxAuthUser);
    const std::string PageId = Store.Get<std::string>("account.page_id", "");
    Options.PageId = AccountIdentity::IsValidPageId(PageId) ? PageId : std::string();
    // v13: the default account (an account key hash, never a raw id). Written by EngineBridge::PersistDefaultAccount.
    const std::string DefaultKey = Store.Get<std::string>("account.default_key", "");
    Options.DefaultAccountKey = AccountDirectory::IsValidKey(DefaultKey) ? DefaultKey : std::string();
}

void SettingsBridge::ApplyLogLevels(const Settings& Store) {
    for (const std::string& Name : Logger::GetLogger().GetCategoryNames()) {
        const QString Level = Q(Store.Get<std::string>(std::string(LogLevelsPrefix) + Name, ""));
        if (const qsizetype Index = LevelNames().indexOf(Level); Index >= 0) {
            Logger::GetLogger().SetCategoryLevel(Name, static_cast<LogLevel>(Index));
        }
    }
}

SettingsBridge::SettingsBridge(std::filesystem::path InSettingsFile, Engine* InEngine, QObject* Parent)
    : QObject(Parent), SettingsFile(std::move(InSettingsFile)), EngineRef(InEngine) {
    Settings Store;
    if (!SettingsFile.empty()) {
        (void)Store.Load(SettingsFile); // missing or corrupt: defaults (Load quarantines bad files)
    }
    for (const Spec& S : Specs()) {
        Values.insert(QLatin1String(S.Key), Sanitised(S, ReadSpec(Store, S)));
    }
    // The saved haptics switch reaches the platform at once (the phone reads only MobilePlatform).
    MobilePlatform::Instance().SetHapticsEnabled(Values.value(QStringLiteral("mobile.haptics")).toBool());
    // The periodic library sync is the engine's (LibrarySyncScheduler, ADR-0170): it gets the
    // interval from EngineOptions at startup and from ApplyLive when it changes.
    refreshCache();
}

SettingsBridge::~SettingsBridge() = default;

SettingsBridge* SettingsBridge::create(QQmlEngine*, QJSEngine*) {
    auto* Bridge = new SettingsBridge(Paths::GetSettingsFile(), AppContext::GetEngine());
    QQmlEngine::setObjectOwnership(Bridge, QQmlEngine::JavaScriptOwnership);
    return Bridge;
}

QString SettingsBridge::GetLogsDirectory() const {
    return QString::fromStdWString(Paths::GetLogsDir().wstring());
}

QString SettingsBridge::GetAppVersion() const {
    return QString::fromUtf8(BuildVersion); // "1.2.3", or "1.2.3-dev+<sha>" outside release builds
}

QVariant SettingsBridge::value(const QString& Key) const {
    return Values.value(Key);
}

QStringList SettingsBridge::choices(const QString& Key) const {
    const Spec* S = Find(Key);
    return S ? S->Choices : QStringList{};
}

bool SettingsBridge::needsRestart(const QString& Key) const {
    const Spec* S = Find(Key);
    return S && S->bRestart;
}

QString SettingsBridge::setValue(const QString& Key, const QVariant& Value) {
    const Spec* S = Find(Key);
    if (!S) {
        return tr("Unknown setting");
    }
    QVariant Clean;
    switch (S->Type) {
        case Spec::Kind::Bool:
            if (Value.typeId() != QMetaType::Bool) {
                return tr("Expected on or off");
            }
            Clean = Value.toBool();
            break;
        case Spec::Kind::Int: {
            bool bOk = false;
            const double Number = Value.toDouble(&bOk);
            if (!bOk || Number != static_cast<double>(static_cast<int>(Number))) {
                return tr("Expected a whole number");
            }
            const int Int = static_cast<int>(Number);
            if (Int < S->Min || Int > S->Max) {
                return tr("Must be between %1 and %2").arg(S->Min).arg(S->Max);
            }
            if (!S->Choices.isEmpty() && !S->Choices.contains(QString::number(Int))) {
                return tr("That isn't one of the choices");
            }
            Clean = Int;
            break;
        }
        case Spec::Kind::String: {
            if (Value.typeId() != QMetaType::QString) {
                return tr("Expected text");
            }
            const QString Text = Value.toString();
            if (!S->Choices.isEmpty() && !S->Choices.contains(Text)) {
                return tr("That isn't one of the choices");
            }
            if (Key == QLatin1String("jam.server_url")) {
                if (const QString Why = ValidateJamServerUrl(Text.trimmed()); !Why.isEmpty()) {
                    return Why;
                }
                Clean = Text.trimmed();
                break;
            }
            if (Key == QLatin1String("migration.spotify_client_id")) {
                const QString Id = Text.trimmed().toLower();
#ifdef Q_OS_ANDROID
                if (!Id.isEmpty()) {
                    return tr("Moving from Spotify runs on the desktop"); // compiled out on Android (ADR-0262)
                }
#else
                if (!Id.isEmpty() && !MigrationBridge::isValidClientId(Id)) {
                    return tr("A Spotify client id is 32 characters, 0-9 and a-f");
                }
#endif
                Clean = Id;
                break;
            }
            if (Key == QLatin1String("jam.server_key")) {
                Result<std::vector<std::string>> Keys = JamServerAuth::ParsePinnedKeys(Text.toStdString());
                if (!Keys) {
                    return QString::fromStdString(Keys.error().Message);
                }
                QStringList Canonical;
                for (const std::string& One : *Keys) {
                    Canonical.push_back(QString::fromStdString(One));
                }
                Clean = Canonical.join(QLatin1Char(','));
                break;
            }
            if (Key.startsWith(QLatin1String("hotkeys.")) && !Text.trimmed().isEmpty()) {
                Result<HotkeyChord> Chord = HotkeyChord::Parse(Text);
                if (!Chord) {
                    return Q(Chord.error().Message);
                }
                Clean = Chord->ToString(); // canonical form
                break;
            }
            if (Key == QLatin1String("discord.client_id") && !Text.isEmpty() && !DiscordFrame::IsValidClientId(Text.trimmed())) {
                return tr("A Discord application id is 17 to 20 digits");
            }
            if (Key == QLatin1String("discord.client_id")) {
                Clean = Text.trimmed();
                break;
            }
            if (Key == QLatin1String("playback.output_device") && (Text.size() > 1024 || !IsHex(Text))) {
                return tr("Unknown output device");
            }
            Clean = Text;
            break;
        }
    }
    if (Values.value(Key) == Clean) {
        return {};
    }
    if (!Persist(Key, Clean)) {
        return tr("Couldn't save the setting");
    }
    Values.insert(Key, Clean);
    ApplyLive(Key, Clean);
    ++Revision;
    emit changed();
    return {};
}

bool SettingsBridge::Persist(const QString& Key, const QVariant& Value) {
    if (SettingsFile.empty()) {
        return true; // memory only (tests)
    }
    Settings Store;
    (void)Store.Load(SettingsFile); // re-read: ThemeManager/SkinManager write the same file
    const std::string K = S(Key);
    switch (Value.typeId()) {
        case QMetaType::Bool: Store.Set<bool>(K, Value.toBool()); break;
        case QMetaType::Int: Store.Set<int>(K, Value.toInt()); break;
        default: Store.Set<std::string>(K, S(Value.toString())); break;
    }
    if (Result<void> Saved = Store.Save(); !Saved) {
        YTM_LOG(LogUI, Warning, "Couldn't save setting {}: {}", K, Saved.error().ToString());
        return false;
    }
    return true;
}

void SettingsBridge::ApplyToTheme(const Settings& Store, Theme& Target) {
    const QString Speed = Sanitised(*Find(QStringLiteral("ui.motion.speed")), ReadSpec(Store, *Find(QStringLiteral("ui.motion.speed")))).toString();
    Target.SetUserMotion(Theme::SpeedScale(Speed), Store.Get<bool>("ui.motion.enabled", true));
    Target.SetTooltipDelay(Sanitised(*Find(QStringLiteral("ui.tooltip_delay_ms")), ReadSpec(Store, *Find(QStringLiteral("ui.tooltip_delay_ms")))).toInt());
}

void SettingsBridge::ApplyLive(const QString& Key, const QVariant& Value) {
    if (Key == QLatin1String("ui.motion.speed") || Key == QLatin1String("ui.motion.enabled")) {
        Theme::Instance().SetUserMotion(Theme::SpeedScale(Values.value(QStringLiteral("ui.motion.speed")).toString()),
                                        Values.value(QStringLiteral("ui.motion.enabled")).toBool());
        return;
    }
    if (Key == QLatin1String("ui.tooltip_delay_ms")) {
        Theme::Instance().SetTooltipDelay(Value.toInt());
        return;
    }
    if (Key == QLatin1String("mobile.haptics")) {
        MobilePlatform::Instance().SetHapticsEnabled(Value.toBool());
        return;
    }
    if (!EngineRef) {
        return;
    }
    if (Key == QLatin1String("library.sync_interval_minutes")) {
        EngineRef->SetLibrarySyncInterval(Value.toInt()); // counted from the last sync; 0 = manual only
        return;
    }
    if (Key == QLatin1String("playback.quality") || Key == QLatin1String("network.mobile_quality") || Key == QLatin1String("network.mobile_prefetch") ||
        Key == QLatin1String("downloads.wifi_only") || Key == QLatin1String("downloads.quality")) {
        // v22 (ADR-0342): the engine re-decides quality, prefetch and downloads for the current network.
        EngineRef->SetNetworkPolicy(NetworkPolicyFrom(Values.value(QStringLiteral("playback.quality")).toString(),
                                                      Values.value(QStringLiteral("network.mobile_quality")).toString(),
                                                      Values.value(QStringLiteral("network.mobile_prefetch")).toBool(),
                                                      Values.value(QStringLiteral("downloads.wifi_only")).toBool(),
                                                      Values.value(QStringLiteral("downloads.quality")).toString(), IsPhoneBuild()));
        return;
    }
    if (Key == QLatin1String("playback.output_device")) {
        EngineRef->SetOutputDevice(S(Value.toString())); // reopens the device mid-track (7.1.4)
    } else if (Key == QLatin1String("playback.normalize")) {
        EngineRef->SetLoudnessNormalization(Value.toBool());
    } else if (Key == QLatin1String("lyrics.lrclib")) {
        EngineRef->SetLrclibEnabled(Value.toBool());
    } else if (Key == QLatin1String("playback.crossfade_seconds")) {
        EngineRef->SetCrossfadeSeconds(Value.toInt());
    } else if (Key == QLatin1String("playback.gapless")) {
        EngineRef->SetGapless(Value.toBool());
    } else if (Key == QLatin1String("cache.max_mb")) {
        EngineRef->SetAudioCacheLimit(static_cast<std::uint64_t>(Value.toInt()) * 1024 * 1024);
        QTimer::singleShot(500, this, &SettingsBridge::refreshCache); // eviction runs on a worker
    }
}

QVariantList SettingsBridge::jamServers() const {
    QVariantList Out;
    for (const JamBuiltinServer& One : JamServers::Builtins()) {
        Out.push_back(QVariantMap{{QStringLiteral("id"), Q(std::string(One.Id))}, {QStringLiteral("label"), Q(std::string(One.Label))}, {QStringLiteral("url"), Q(std::string(One.Url))}});
    }
    return Out;
}

QString SettingsBridge::jamServerChoice() const {
    return Q(JamServers::EffectiveChoice(S(Values.value(QStringLiteral("jam.server")).toString()), S(Values.value(QStringLiteral("jam.server_url")).toString())));
}

QVariantList SettingsBridge::logCategories() const {
    QVariantList Out;
    for (const std::string& Name : Logger::GetLogger().GetCategoryNames()) {
        const std::optional<LogLevel> Level = Logger::GetLogger().GetCategoryLevel(Name);
        Out.push_back(QVariantMap{{QStringLiteral("name"), Q(Name)},
                                  {QStringLiteral("level"), Level ? LevelNames().value(static_cast<int>(*Level)) : QStringLiteral("info")}});
    }
    return Out;
}

QString SettingsBridge::setLogLevel(const QString& Category, const QString& Level) {
    const qsizetype Index = LevelNames().indexOf(Level);
    if (Index < 0) {
        return tr("Unknown log level");
    }
    if (!IsKnownCategory(Category)) {
        return tr("Unknown log category");
    }
    const QString Key = QLatin1String(LogLevelsPrefix) + Category;
    if (!Persist(Key, Level)) {
        return tr("Couldn't save the setting");
    }
    Logger::GetLogger().SetCategoryLevel(S(Category), static_cast<LogLevel>(Index));
    Values.insert(Key, Level);
    ++Revision;
    emit changed();
    return {};
}

bool SettingsBridge::openLogsFolder() const {
    // No path from QML: always the logs folder, which main() registers with ExternalUrlGuard.
    return QDesktopServices::openUrl(QUrl::fromLocalFile(GetLogsDirectory()));
}

void SettingsBridge::refreshOutputDevices() {
    // Both guards are made here, on the GUI thread (PostToGui's rule).
    QThreadPool::globalInstance()->start([Guard = QPointer<QObject>(this), Self = QPointer<SettingsBridge>(this)] {
        // WASAPI enumeration does COM calls: off the GUI thread.
        const std::vector<OutputDevice> Devices = ListOutputDevices();
        QVariantList Rows{QVariantMap{{QStringLiteral("id"), QString()}, {QStringLiteral("name"), tr("System default")}, {QStringLiteral("isDefault"), true}}};
        for (const OutputDevice& D : Devices) {
            Rows.push_back(QVariantMap{{QStringLiteral("id"), Q(D.Id)}, {QStringLiteral("name"), Q(D.Name)}, {QStringLiteral("isDefault"), false}});
        }
        PostToGui(Guard, [Self, Rows] {
            Self->OutputDevices = Rows;
            emit Self->outputDevicesChanged();
        });
    });
}

void SettingsBridge::refreshCache() {
    QVariantMap Info{{QStringLiteral("available"), false},
                     {QStringLiteral("limitBytes"), static_cast<qulonglong>(Values.value(QStringLiteral("cache.max_mb")).toInt()) * 1024 * 1024}};
    if (EngineRef) {
        const AudioCacheInfo Cache = EngineRef->GetAudioCacheInfo();
        Info.insert(QStringLiteral("available"), Cache.bAvailable);
        Info.insert(QStringLiteral("directory"), Q(Cache.Directory));
        Info.insert(QStringLiteral("totalBytes"), static_cast<qulonglong>(Cache.TotalBytes));
        // The limit applies to the cache only; downloads are shown on their own (ADR-0240).
        Info.insert(QStringLiteral("cacheBytes"), static_cast<qulonglong>(Cache.TotalBytes - Cache.PinnedBytes));
        Info.insert(QStringLiteral("pinnedBytes"), static_cast<qulonglong>(Cache.PinnedBytes));
        Info.insert(QStringLiteral("trackCount"), static_cast<int>(Cache.TrackCount));
        Info.insert(QStringLiteral("cacheCount"), static_cast<int>(Cache.TrackCount - Cache.Downloads.size()));
        Info.insert(QStringLiteral("downloadCount"), static_cast<int>(Cache.Downloads.size()));
    }
    CacheInfo = Info;
    emit cacheChanged();
}

void SettingsBridge::clearCache() {
    if (!EngineRef) {
        return;
    }
    EngineRef->ClearAudioCache([this, Self = QPointer<QObject>(this)](Result<void> R) {
        PostToGui(Self, [this, bOk = R.has_value(), M = R ? QString() : Q(R.error().Message)] {
            refreshCache();
            emit toast(bOk ? tr("Cache cleared. Downloads were kept.") : tr("Couldn't clear the cache: %1").arg(M));
        });
    });
}

QString SettingsBridge::DiagnosticSettingsSummary() const {
    QStringList Lines;
    for (const Spec& S : Specs()) {
        const QString Key = QLatin1String(S.Key);
        const QVariant V = Values.value(Key, S.Default);
        QString Shown;
        switch (S.Type) {
            case Spec::Kind::Bool: Shown = V.toBool() ? QStringLiteral("true") : QStringLiteral("false"); break;
            case Spec::Kind::Int: Shown = QString::number(V.toInt()); break;
            case Spec::Kind::String:
                // Choices and hotkey chords are vocabulary; other free text (device id, Jam
                // server, Discord id) could identify the user or their setup.
                if (!S.Choices.isEmpty() || Key.startsWith(QStringLiteral("hotkeys."))) {
                    Shown = V.toString().isEmpty() ? QStringLiteral("<empty>") : V.toString();
                } else {
                    Shown = V.toString().isEmpty() ? QStringLiteral("<empty>") : QStringLiteral("<set>");
                }
                break;
        }
        Lines << QStringLiteral("%1 = %2").arg(Key, Shown);
    }
    for (auto It = Values.begin(); It != Values.end(); ++It) {
        if (It.key().startsWith(QLatin1String(LogLevelsPrefix))) {
            Lines << QStringLiteral("%1 = %2").arg(It.key(), It.value().toString());
        }
    }
    return Lines.join(QLatin1Char('\n'));
}

void SettingsBridge::saveDiagnosticBundle(const QUrl& Folder) {
    if (bDiagnosticsBusy) {
        return;
    }
    if (!Folder.isLocalFile() || Folder.toLocalFile().startsWith(QStringLiteral("//"))) {
        emit diagnosticBundleSaved(false, tr("Pick a folder on this computer."));
        return;
    }
    DiagnosticBundle::Request Request;
    Request.LogsDir = Paths::GetLogsDir();
    Request.OutputFolder = std::filesystem::path(Folder.toLocalFile().toStdWString());
    Request.About = {{"App", EngineVersion},
                     {"Engine", EngineVersion},
                     {"Qt", qVersion()},
#ifdef QT_DEBUG
                     {"Build", "debug"},
#else
                     {"Build", "release"},
#endif
                     {"Operating system", DiagnosticBundle::OperatingSystem()},
                     {"Signed in", EngineRef && EngineRef->IsSignedIn() ? "yes" : "no"}};
    Request.SettingsSummary = S(DiagnosticSettingsSummary());
    // Who to scrub comes from the account the engine knows, never from a constant.
    if (EngineRef) {
        if (const std::optional<AccountInfo> Account = EngineRef->GetAccount(); Account) {
            Request.Redaction.AccountIdentifiers = {Account->Name, Account->Handle};
        }
    }
    Request.Redaction.UserProfileDir = S(QDir::toNativeSeparators(QDir::homePath()));
    Logger::GetLogger().Flush(); // the live ytm.log, up to this moment

    bDiagnosticsBusy = true;
    emit diagnosticsBusyChanged();
    QThreadPool::globalInstance()->start([Guard = QPointer<QObject>(this), Self = QPointer<SettingsBridge>(this), Request = std::move(Request)] {
        Result<std::filesystem::path> Written = DiagnosticBundle::Write(Request);
        const bool bOk = Written.has_value();
        const QString Detail = bOk ? QString::fromStdWString(Written->wstring()) : Q(Written.error().Message);
        PostToGui(Guard, [Self, bOk, Detail] {
            Self->bDiagnosticsBusy = false;
            emit Self->diagnosticsBusyChanged();
            if (bOk) {
                if (qobject_cast<QGuiApplication*>(QCoreApplication::instance())) { // GUI-less test runners have no clipboard
                    QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(Detail));
                }
                emit Self->toast(tr("Diagnostic bundle saved. Its path is on the clipboard."));
            } else {
                emit Self->toast(tr("Couldn't save the diagnostic bundle: %1").arg(Detail));
            }
            emit Self->diagnosticBundleSaved(bOk, Detail);
        });
    });
}

} // namespace unsignedhx
