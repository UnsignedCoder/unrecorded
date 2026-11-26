#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <thread>

#include "app/Public/Platform/DiscordFrame.h"
#include "app/Public/Platform/HotkeyChord.h"
#include "app/Public/Platform/LaunchArguments.h"
#include "app/Public/Platform/LinkRouter.h"
#include "app/Public/Platform/MediaSessionState.h"
#include "app/Public/Platform/WindowsIntegration.h"

#ifdef Q_OS_WIN
#include <windows.h>

#include "app/Public/Platform/Win/DiscordPresence.h"
#include "app/Public/Platform/Win/ShellRegistration.h"
#include "app/Public/Platform/Win/SingleInstance.h"
#include "SmtcProbe.h"
#endif
#include <QQuickWindow>

#include "app/Public/Bridge/PlayerBridge.h"
#include "app/Public/Bridge/SettingsBridge.h"

using namespace unsignedhx;

/** Phase 9 Windows integration: the testable logic and the Win32 pieces that can run headless. */
class PlatformTests : public QObject {
    Q_OBJECT

private slots:
    // --- 9.5 links ---

    /** Every supported link shape maps to the right target. */
    void LinksMapToTheirTargets() {
        auto Parse = [](const char* Text) { return LinkRouter::Parse(QString::fromLatin1(Text)); };
        auto Play = Parse("https://music.youtube.com/watch?v=dQw4w9WgXcQ&si=abc");
        QVERIFY(Play);
        QCOMPARE(Play->Type, LinkTarget::Kind::Play);
        QCOMPARE(Play->VideoId, QStringLiteral("dQw4w9WgXcQ"));
        QVERIFY(Play->PlaylistId.isEmpty());

        auto InList = Parse("https://music.youtube.com/watch?v=dQw4w9WgXcQ&list=RDAMVMdQw4w9WgXcQ");
        QVERIFY(InList);
        QCOMPARE(InList->PlaylistId, QStringLiteral("RDAMVMdQw4w9WgXcQ"));

        auto Playlist = Parse("https://music.youtube.com/playlist?list=PLrAXtmErZgOeiKm4sgNOknGvNjby9efdf");
        QVERIFY(Playlist);
        QCOMPARE(Playlist->Type, LinkTarget::Kind::Playlist);
        QCOMPARE(Playlist->ToRoute().value("page").toString(), QStringLiteral("playlist"));

        auto Vl = Parse("https://music.youtube.com/browse/VLPLrAXtmErZgOeiKm4sgNOknGvNjby9efdf");
        QVERIFY(Vl);
        QCOMPARE(Vl->Type, LinkTarget::Kind::Playlist);
        QCOMPARE(Vl->PlaylistId, QStringLiteral("PLrAXtmErZgOeiKm4sgNOknGvNjby9efdf"));

        auto Album = Parse("https://music.youtube.com/browse/MPREb_4pL8gzRtw1p");
        QVERIFY(Album);
        QCOMPARE(Album->Type, LinkTarget::Kind::Album);
        QCOMPARE(Album->ToRoute().value("props").toMap().value("browseId").toString(), QStringLiteral("MPREb_4pL8gzRtw1p"));

        auto Artist = Parse("https://music.youtube.com/channel/UCuAXFkgsw1L7xaCfnd5JJOw");
        QVERIFY(Artist);
        QCOMPARE(Artist->Type, LinkTarget::Kind::Artist);
        QCOMPARE(Artist->ToRoute().value("page").toString(), QStringLiteral("artist"));
        QCOMPARE(Parse("https://music.youtube.com/browse/UCuAXFkgsw1L7xaCfnd5JJOw")->Type, LinkTarget::Kind::Artist);

        QCOMPARE(Parse("https://music.youtube.com/browse/FEmusic_charts")->ToRoute().value("page").toString(), QStringLiteral("charts"));
        QCOMPARE(Parse("https://music.youtube.com/browse/FEmusic_moods_and_genres")->ToRoute().value("page").toString(), QStringLiteral("browse"));

        auto Short = Parse("https://youtu.be/dQw4w9WgXcQ?si=xyz");
        QVERIFY(Short);
        QCOMPARE(Short->Type, LinkTarget::Kind::Play);
        QVERIFY(Parse("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
        QVERIFY(Parse("http://music.youtube.com/watch?v=dQw4w9WgXcQ")); // upgraded, still allowlisted
        QVERIFY(Parse("  https://music.youtube.com/watch?v=dQw4w9WgXcQ  ")); // paste whitespace trimmed

        auto Own = Parse("unrecorded://watch?v=dQw4w9WgXcQ");
        QVERIFY(Own);
        QCOMPARE(Own->Type, LinkTarget::Kind::Play);
        QCOMPARE(Parse("unrecorded://browse/MPREb_4pL8gzRtw1p")->Type, LinkTarget::Kind::Album);
        QCOMPARE(Parse("UNRECORDED://playlist?list=PLabc")->Type, LinkTarget::Kind::Playlist);
    }

    /** Jam links parse (Phase 10 joins them), only through our own scheme. */
    void JamLinksParse() {
        auto Jam = LinkRouter::Parse(QStringLiteral("unrecorded://jam/AbCdEfGhIjKlMnOpQrStUv"));
        QVERIFY(Jam);
        QCOMPARE(Jam->Type, LinkTarget::Kind::Jam);
        QVERIFY(LinkRouter::Parse(QStringLiteral("unrecorded://jam/0123456789abcdef0123456789abcdef")));
        QVERIFY(!LinkRouter::Parse(QStringLiteral("unrecorded://jam/short")));
        QVERIFY(!LinkRouter::Parse(QStringLiteral("https://music.youtube.com/jam/AbCdEfGhIjKlMnOpQrStUv")));
    }

    /** Hostile and look-alike links are refused (the M9 link threat list). */
    void HostileLinksAreRefused() {
        const char* Bad[] = {
            "https://music.youtube.com.evil.example/watch?v=dQw4w9WgXcQ",  // look-alike host
            "https://evil.example/music.youtube.com/watch?v=dQw4w9WgXcQ",  // host in the path
            "https://user@music.youtube.com/watch?v=dQw4w9WgXcQ",          // user info
            "https://music.youtube.com:8443/watch?v=dQw4w9WgXcQ",          // port
            "javascript:alert(1)",
            "file:///C:/Windows/System32/calc.exe",
            "ms-msdt:/id PCWDiagnostic",
            "\\\\attacker\\share\\x",
            "unrecorded://watch?v=dQw4w9WgXcQ\" --gpu-launcher=calc",       // quote + injected flag
            "unrecorded://watch?v=dQw4w9WgXcQ --flag",                     // whitespace
            "unrecorded://watch?v=dQw4w9WgXc",                             // 10-char id
            "unrecorded://watch?v=dQw4w9WgXcQQ",                           // 12-char id
            "unrecorded://watch?v=dQw4w9Wg%22cQ",                          // percent-escape in an id
            "unrecorded://watch?v=dQw4w9WgXcQ&v=aaaaaaaaaaa",              // duplicate parameter
            "unrecorded://browse/../../etc",                               // traversal
            "unrecorded://browse/XYZabc",                                  // unknown browse prefix
            "unrecorded://settings",                                       // unknown route
            "https://music.youtube.com/watch?v=dQw4w9WgXcQ\r\nX: y",        // control characters
            "https://music.youtube.com/watch?v=dQw4w9WgXcQ\xE2\x80\xAE",    // RTL override (non-ASCII)
        };
        for (const char* Text : Bad) {
            QVERIFY2(!LinkRouter::Parse(QString::fromUtf8(Text)), Text);
        }
        QVERIFY(!LinkRouter::Parse(QString(3000, u'a')));
        QVERIFY(!LinkRouter::LooksLikeLink(QStringLiteral("daft punk")));
        QVERIFY(LinkRouter::LooksLikeLink(QStringLiteral("https://music.youtube.com/watch?v=x")));
    }

    // --- 9.5 command line ---

    /** Only the closed grammar passes; anything after --url <link> refuses the whole line. */
    void LaunchArgumentsAreAClosedGrammar() {
        QVERIFY(LaunchArguments::Parse({}));
        QVERIFY(LaunchArguments::Parse({QStringLiteral("--autostart")})->bAutostart);
        auto Url = LaunchArguments::Parse({QStringLiteral("--url"), QStringLiteral("unrecorded://watch?v=dQw4w9WgXcQ")});
        QVERIFY(Url);
        QCOMPARE(Url->Url, QStringLiteral("unrecorded://watch?v=dQw4w9WgXcQ"));
        // The Electron/Teams/Zoom pattern: a link that broke out of "%1" adds flags.
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("--url"), QStringLiteral("unrecorded://x"), QStringLiteral("--gpu-launcher=calc.exe")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("--url")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("--url"), QStringLiteral("--autostart")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("--url=unrecorded://x")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("-platformpluginpath"), QStringLiteral("C:\\evil")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("--autostart"), QStringLiteral("--url"), QStringLiteral("x")}));
        QVERIFY(!LaunchArguments::Parse({QStringLiteral("unrecorded://watch?v=dQw4w9WgXcQ")})); // bare link: not our grammar
    }

    /** The registered command quotes both the exe and %1, and nothing else. */
    void RegisteredCommandsAreQuoted() {
        QCOMPARE(LaunchArguments::ProtocolCommand(QStringLiteral("C:\\Program Files\\Unrecorded\\ytm-desktop.exe")),
                 QStringLiteral("\"C:\\Program Files\\Unrecorded\\ytm-desktop.exe\" --url \"%1\""));
        QCOMPARE(LaunchArguments::AutostartCommand(QStringLiteral("C:\\a b\\u.exe")), QStringLiteral("\"C:\\a b\\u.exe\" --autostart"));
        // An exe path containing "%2" isn't re-substituted.
        QCOMPARE(LaunchArguments::ProtocolCommand(QStringLiteral("C:\\x%2\\u.exe")), QStringLiteral("\"C:\\x%2\\u.exe\" --url \"%1\""));
    }

    /** What a second instance forwards is re-validated on arrival. */
    void ForwardedArgumentsAreRevalidated() {
        LaunchArguments Args;
        Args.Url = QStringLiteral("unrecorded://watch?v=dQw4w9WgXcQ");
        auto Back = WindowsIntegration::DecodeForward(WindowsIntegration::EncodeForward(Args));
        QVERIFY(Back);
        QCOMPARE(Back->Url, Args.Url);
        QVERIFY(!WindowsIntegration::DecodeForward(QByteArrayLiteral("[\"--url\",\"x\",\"--evil\"]")));
        QVERIFY(!WindowsIntegration::DecodeForward(QByteArrayLiteral("{\"url\":1}")));
        QVERIFY(!WindowsIntegration::DecodeForward(QByteArrayLiteral("[1,2]")));
        QVERIFY(!WindowsIntegration::DecodeForward(QByteArrayLiteral("not json")));
        QVERIFY(WindowsIntegration::DecodeForward(QByteArrayLiteral("[]"))); // plain second launch: just come to the front
    }

    // --- 9.2 hotkeys ---

    /** Parsing, aliases, canonical form and the "needs a real modifier" rule. */
    void HotkeyChordsParseAndRoundTrip() {
        auto Chord = HotkeyChord::Parse(QStringLiteral(" control + shift + p "));
        QVERIFY(Chord);
        QCOMPARE(Chord->Modifiers, std::uint32_t{HotkeyChord::Control | HotkeyChord::Shift});
        QCOMPARE(Chord->VirtualKey, std::uint32_t{0x50});
        QCOMPARE(Chord->ToString(), QStringLiteral("Ctrl+Shift+P"));
        QCOMPARE(HotkeyChord::Parse(QStringLiteral("Win+Alt+PgDn"))->ToString(), QStringLiteral("Alt+Win+PageDown"));
        QCOMPARE(HotkeyChord::Parse(QStringLiteral("Ctrl+F10"))->VirtualKey, std::uint32_t{0x79});
        QCOMPARE(HotkeyChord::Parse(QStringLiteral("Ctrl+Num5"))->VirtualKey, std::uint32_t{0x65});
        QVERIFY(HotkeyChord::Parse(QStringLiteral("F13"))); // high F-keys may stand alone
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("P")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Shift+P")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("F5")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Ctrl+Ctrl+P")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Ctrl+P+Q")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Ctrl+")));
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Ctrl+MediaPlay"))); // media keys belong to SMTC
        QVERIFY(!HotkeyChord::Parse(QStringLiteral("Ctrl+F25")));
        QVERIFY(!HotkeyChord::Parse(QString()));
    }

    /** The settings page's key capture maps Qt keys to the same chords. */
    void HotkeyChordsFromQtKeys() {
        auto Chord = HotkeyChord::FromQtKey(Qt::Key_Right, Qt::ControlModifier | Qt::AltModifier);
        QVERIFY(Chord);
        QCOMPARE(Chord->ToString(), QStringLiteral("Ctrl+Alt+Right"));
        QCOMPARE(HotkeyChord::FromQtKey(Qt::Key_5, Qt::ControlModifier | Qt::KeypadModifier)->ToString(), QStringLiteral("Ctrl+Num5"));
        QCOMPARE(HotkeyChord::FromQtKey(Qt::Key_Space, Qt::MetaModifier | Qt::ShiftModifier)->ToString(), QStringLiteral("Shift+Win+Space"));
        QVERIFY(!HotkeyChord::FromQtKey(Qt::Key_A, Qt::NoModifier));
        QVERIFY(!HotkeyChord::FromQtKey(Qt::Key_MediaPlay, Qt::ControlModifier));
    }

    // --- 9.6 Discord ---

    /** Frames are opcode | length | JSON, little-endian; decoding caps sizes and opcodes. */
    void DiscordFramesEncodeAndDecode() {
        const QByteArray Json = DiscordFrame::HandshakeJson(QStringLiteral("123456789012345678"));
        QCOMPARE(Json, QByteArrayLiteral("{\"client_id\":\"123456789012345678\",\"v\":1}"));
        const QByteArray Frame = DiscordFrame::Encode(DiscordFrame::Opcode::Handshake, Json);
        QCOMPARE(Frame.size(), Json.size() + 8);
        QCOMPARE(qFromLittleEndian<std::uint32_t>(Frame.constData()), 0u);
        QCOMPARE(qFromLittleEndian<std::uint32_t>(Frame.constData() + 4), static_cast<std::uint32_t>(Json.size()));
        DiscordFrame::Opcode Code{};
        std::uint32_t Length = 0;
        QVERIFY(DiscordFrame::DecodeHeader(DiscordFrame::Encode(DiscordFrame::Opcode::Frame, "{}"), Code, Length));
        QCOMPARE(Code, DiscordFrame::Opcode::Frame);
        QCOMPARE(Length, 2u);
        QByteArray Huge(8, '\0');
        qToLittleEndian<std::uint32_t>(1, Huge.data());
        qToLittleEndian<std::uint32_t>(DiscordFrame::MaxPayload + 1, Huge.data() + 4);
        QVERIFY(!DiscordFrame::DecodeHeader(Huge, Code, Length));
        QByteArray BadOp(8, '\0');
        qToLittleEndian<std::uint32_t>(9, BadOp.data());
        QVERIFY(!DiscordFrame::DecodeHeader(BadOp, Code, Length));
        QVERIFY(!DiscordFrame::DecodeHeader(QByteArray(4, '\0'), Code, Length));
    }

    /** SET_ACTIVITY carries only title, artist and timestamps; text is fitted to Discord's limits. */
    void DiscordActivityCarriesOnlyTitleArtistAndTimes() {
        DiscordActivity Activity{QStringLiteral("Song"), QStringLiteral("Artist"), 1000, 181000};
        const QJsonObject Doc = QJsonDocument::fromJson(DiscordFrame::SetActivityJson(42, Activity, QStringLiteral("7"))).object();
        QCOMPARE(Doc.value("cmd").toString(), QStringLiteral("SET_ACTIVITY"));
        QCOMPARE(Doc.value("nonce").toString(), QStringLiteral("7"));
        const QJsonObject Args = Doc.value("args").toObject();
        QCOMPARE(Args.value("pid").toInt(), 42);
        const QJsonObject A = Args.value("activity").toObject();
        QCOMPARE(A.keys(), (QStringList{"details", "state", "timestamps", "type"}));
        QCOMPARE(A.value("details").toString(), QStringLiteral("Song"));
        QCOMPARE(A.value("timestamps").toObject().value("end").toInteger(), 181000);
        // Paused: no timestamps. Cleared: no activity key at all.
        const QJsonObject Paused = QJsonDocument::fromJson(DiscordFrame::SetActivityJson(1, DiscordActivity{QStringLiteral("Song"), QStringLiteral("Artist"), 0, 0}, "n"))
                                       .object().value("args").toObject().value("activity").toObject();
        QVERIFY(!Paused.contains("timestamps"));
        const QJsonObject Cleared = QJsonDocument::fromJson(DiscordFrame::SetActivityJson(1, std::nullopt, "n")).object().value("args").toObject();
        QVERIFY(!Cleared.contains("activity"));
        QCOMPARE(DiscordFrame::FitText(QString(300, u'x')).size(), 128);
        QVERIFY(DiscordFrame::FitText(QStringLiteral("x")).isEmpty());
        QVERIFY(DiscordFrame::IsValidClientId(QStringLiteral("123456789012345678")));
        QVERIFY(!DiscordFrame::IsValidClientId(QStringLiteral("12345")));
        QVERIFY(!DiscordFrame::IsValidClientId(QStringLiteral("12345678901234567a")));
    }

    // --- 9.1 / 9.4 state mapping ---

    /** Player states map to SMTC status, taskbar progress, keep-awake and the tooltip. */
    void MediaSessionStateMapping() {
        const QVariantMap Track{{"videoId", "dQw4w9WgXcQ"}, {"title", "Song"}, {"artistsText", "Artist"}, {"albumName", "Album"}, {"thumbnail", "https://i.ytimg.com/x.jpg"}};
        auto Playing = MediaSessionState::FromPlayer("playing", Track, 5000, 200000);
        QCOMPARE(Playing.PlaybackStatus, MediaSessionState::Status::Playing);
        QCOMPARE(static_cast<int>(Playing.PlaybackStatus), 3); // == MediaPlaybackStatus::Playing
        QVERIFY(Playing.IsPlaying());
        QCOMPARE(Playing.TaskbarProgress(), MediaSessionState::Progress::Normal);
        QCOMPARE(Playing.Tooltip("Unrecorded"), QStringLiteral("Song \u2013 Artist"));
        auto Paused = MediaSessionState::FromPlayer("paused", Track, 5000, 200000);
        QCOMPARE(static_cast<int>(Paused.PlaybackStatus), 4);
        QVERIFY(!Paused.IsPlaying()); // no keep-awake while paused
        QCOMPARE(Paused.TaskbarProgress(), MediaSessionState::Progress::Paused);
        auto Loading = MediaSessionState::FromPlayer("buffering", Track, 0, 200000);
        QCOMPARE(Loading.PlaybackStatus, MediaSessionState::Status::Changing);
        QVERIFY(!Loading.IsPlaying());
        QVERIFY(Loading.ShowsPause());
        QCOMPARE(MediaSessionState::FromPlayer("ended", Track, 200000, 200000).TaskbarProgress(), MediaSessionState::Progress::None);
        // A queue restored at startup: a track, not playing yet. The overlay shows it, stopped.
        auto Restored = MediaSessionState::FromPlayer("idle", Track, 0, 213000);
        QVERIFY(Restored.HasTrack());
        QCOMPARE(Restored.PlaybackStatus, MediaSessionState::Status::Stopped);
        QCOMPARE(Restored.Title, QStringLiteral("Song"));
        auto Idle = MediaSessionState::FromPlayer("idle", {}, 0, 0);
        QVERIFY(!Idle.HasTrack());
        QCOMPARE(Idle.Tooltip("Unrecorded"), QStringLiteral("Unrecorded"));
        QCOMPARE(MediaSessionState::FromPlayer("playing", Track, 999999, 1000).PositionMs, qint64{1000}); // clamped
        QVariantMap Long = Track;
        Long["title"] = QString(200, u't');
        QCOMPARE(MediaSessionState::FromPlayer("playing", Long, 0, 1).Tooltip("x").size(), MediaSessionState::MaxTooltip);
    }

#ifdef Q_OS_WIN
    // --- Win32 pieces ---

    /** Registration writes exactly the documented keys under HKCU and removes them again (scratch key). */
    void ShellRegistrationWritesAndRemovesHkcuKeys() {
        const std::wstring Root = L"Software\\UnrecordedTests\\" + std::to_wstring(GetCurrentProcessId());
        const ShellRegistration Registry(Root + L"\\Classes", Root + L"\\Run");
        const std::wstring Exe = L"C:\\Program Files\\Unrecorded\\ytm-desktop.exe";
        QVERIFY(!Registry.GetProtocolCommand());
        QVERIFY(Registry.RegisterProtocol(Exe));
        QCOMPARE(QString::fromStdWString(*Registry.GetProtocolCommand()), QStringLiteral("\"C:\\Program Files\\Unrecorded\\ytm-desktop.exe\" --url \"%1\""));
        QVERIFY(!Registry.RegisterProtocol(L"C:\\x\" --evil \"y.exe")); // a quote can't get into the command
        QVERIFY(Registry.EnableAutostart(Exe));
        QCOMPARE(QString::fromStdWString(*Registry.GetAutostartCommand()), QStringLiteral("\"C:\\Program Files\\Unrecorded\\ytm-desktop.exe\" --autostart"));
        QVERIFY(Registry.UnregisterProtocol());
        QVERIFY(Registry.DisableAutostart());
        QVERIFY(!Registry.GetProtocolCommand());
        QVERIFY(!Registry.GetAutostartCommand());
        QVERIFY(Registry.UnregisterProtocol()); // idempotent
        QVERIFY(Registry.DisableAutostart());
        RegDeleteTreeW(HKEY_CURRENT_USER, Root.c_str());
        RegDeleteKeyW(HKEY_CURRENT_USER, Root.c_str());
    }

    /** First claim is primary, the next is secondary; a forwarded message arrives intact; oversize is refused. */
    void SingleInstanceForwardsToThePrimary() {
        const std::wstring Id = L"UnrecordedTest." + std::to_wstring(GetCurrentProcessId());
        std::unique_ptr<SingleInstance> Primary;
        auto First = SingleInstance::Claim(Id, Primary);
        QVERIFY(First);
        QCOMPARE(*First, SingleInstance::Role::Primary);
        QVERIFY(Primary);
        std::unique_ptr<SingleInstance> Second;
        auto Again = SingleInstance::Claim(Id, Second);
        QVERIFY(Again);
        QCOMPARE(*Again, SingleInstance::Role::Secondary);
        QVERIFY(!Second);

        std::mutex Lock;
        std::string Received;
        std::atomic<int> Count{0};
        QVERIFY(Primary->Listen([&](std::string Message) {
            std::scoped_lock Guard(Lock);
            Received = std::move(Message);
            ++Count;
        }));
        QVERIFY(SingleInstance::Forward(Id, "[\"--url\",\"unrecorded://watch?v=dQw4w9WgXcQ\"]"));
        QTRY_COMPARE_WITH_TIMEOUT(Count.load(), 1, 3000);
        {
            std::scoped_lock Guard(Lock);
            QCOMPARE(QString::fromStdString(Received), QStringLiteral("[\"--url\",\"unrecorded://watch?v=dQw4w9WgXcQ\"]"));
        }
        QVERIFY(!SingleInstance::Forward(Id, std::string(SingleInstance::MaxMessage + 1, 'x')));
        QVERIFY(SingleInstance::Forward(Id, "[]")); // the listener survives and takes the next one
        QTRY_COMPARE_WITH_TIMEOUT(Count.load(), 2, 3000);
        Primary.reset(); // stops the listener promptly
        QVERIFY(!SingleInstance::Forward(Id, "[]", 300));
    }

    /**
     * 9.6 against a stand-in Discord on `discord-ipc-9`: handshake with the configured id, READY,
     * then a SET_ACTIVITY with only title, artist and timestamps. Skipped when a real Discord
     * (or anything else) serves a lower pipe number, so we never talk to the real client.
     */
    void DiscordPresenceSpeaksTheIpcProtocol() {
        for (int N = 0; N < 9; ++N) {
            if (WaitNamedPipeW((L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(N)).c_str(), 0) || GetLastError() != ERROR_FILE_NOT_FOUND) {
                QSKIP("A Discord IPC pipe exists on this machine");
            }
        }
        HANDLE Server = CreateNamedPipeW(L"\\\\.\\pipe\\discord-ipc-9", PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
        QVERIFY(Server != INVALID_HANDLE_VALUE);
        std::atomic<bool> bDone{false};
        QByteArray Handshake;
        QByteArray Activity;
        std::thread Fake([&] {
            auto ReadFrame = [&](QByteArray& Out) {
                char Header[8];
                DWORD Got = 0;
                if (!ReadFile(Server, Header, 8, &Got, nullptr) || Got != 8) return false;
                const auto Length = qFromLittleEndian<std::uint32_t>(Header + 4);
                Out.resize(Length);
                return Length == 0 || (ReadFile(Server, Out.data(), Length, &Got, nullptr) && Got == Length);
            };
            if (ConnectNamedPipe(Server, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
                if (ReadFrame(Handshake)) {
                    const QByteArray Ready = DiscordFrame::Encode(DiscordFrame::Opcode::Frame, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\"}");
                    DWORD Written = 0;
                    WriteFile(Server, Ready.constData(), static_cast<DWORD>(Ready.size()), &Written, nullptr);
                    ReadFrame(Activity);
                }
            }
            bDone = true;
        });
        std::atomic<int> Connected{0};
        {
            DiscordPresence Presence([&](DiscordPresence::Status S) { if (S == DiscordPresence::Status::Connected) ++Connected; });
            Presence.SetActivity(DiscordActivity{QStringLiteral("Probe Song"), QStringLiteral("Probe Artist"), 1000, 2000});
            Presence.Configure(true, QStringLiteral("123456789012345678"));
            QTRY_VERIFY_WITH_TIMEOUT(bDone.load(), 10000);
        }
        Fake.join();
        CloseHandle(Server);
        QCOMPARE(Connected.load(), 1);
        QCOMPARE(QJsonDocument::fromJson(Handshake).object().value("client_id").toString(), QStringLiteral("123456789012345678"));
        const QJsonObject Sent = QJsonDocument::fromJson(Activity).object();
        QCOMPARE(Sent.value("cmd").toString(), QStringLiteral("SET_ACTIVITY"));
        const QJsonObject A = Sent.value("args").toObject().value("activity").toObject();
        QCOMPARE(A.value("details").toString(), QStringLiteral("Probe Song"));
        QCOMPARE(A.value("state").toString(), QStringLiteral("Probe Artist"));
        QCOMPARE(A.keys(), (QStringList{"details", "state", "timestamps", "type"}));
    }

    /**
     * End to end (9.1): the integration attached to a real window publishes the player's track,
     * status and timeline, read back through the same consumer API the media flyout uses.
     */
    void SmtcPublishesThePlayersTrack() {
        PlayerBridge Player(nullptr);
        SettingsBridge Settings({}, nullptr);
        WindowsIntegration Desktop(&Player, &Settings);
        QQuickWindow Window;
        Window.resize(400, 300);
        Window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&Window));
        Desktop.Attach(&Window);

        PlaybackSnapshot Snapshot;
        QueueItem Item;
        Item.Song.VideoId = "dQw4w9WgXcQ";
        Item.Song.Title = "Probe Song";
        Item.Song.Artists = {ArtistRef{"UCuAXFkgsw1L7xaCfnd5JJOw", "Probe Artist"}};
        Item.Song.Album = AlbumRef{"MPREb_x", "Probe Album"};
        Item.ItemId = 1;
        Snapshot.Current = Item;
        Snapshot.State = PlayerState::Playing;
        Snapshot.Position = std::chrono::milliseconds(5000);
        Snapshot.Duration = std::chrono::milliseconds(213000);
        Player.Apply(Snapshot);

        tests::SmtcProbeResult Seen;
        QTRY_VERIFY_WITH_TIMEOUT(tests::ProbeOwnSmtcSession(Seen) && Seen.Title == L"Probe Song" && Seen.Status == 4, 8000);
        QCOMPARE(QString::fromStdWString(Seen.Artist), QStringLiteral("Probe Artist"));
        QCOMPARE(QString::fromStdWString(Seen.Album), QStringLiteral("Probe Album"));
        QCOMPARE(Seen.EndMs, std::int64_t{213000});
        QVERIFY(Seen.PositionMs >= 4000 && Seen.PositionMs <= 7000);

        Snapshot.State = PlayerState::Paused;
        Player.Apply(Snapshot);
        QTRY_VERIFY_WITH_TIMEOUT(tests::ProbeOwnSmtcSession(Seen) && Seen.Status == 5, 8000); // consumer-side Paused
    }
#endif
};

QTEST_MAIN(PlatformTests)
#include "PlatformTests.moc"
