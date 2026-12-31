#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include "app/Public/Platform/DiscordFrame.h"
#include "app/Public/Platform/HotkeyChord.h"
#include "app/Public/Platform/LaunchArguments.h"
#include "app/Public/Platform/LinkRouter.h"
#include "app/Public/Platform/MediaSessionState.h"
#include "app/Public/Platform/WindowsIntegration.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "engine/Public/Playback/PlaybackSessionState.h"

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

#ifdef Q_OS_WIN
namespace {
    /** A pipe base name only this test run uses (never Discord's own `discord-ipc-`). */
    std::wstring TestPipeBase(const wchar_t* Tag) {
        return L"\\\\.\\pipe\\unrecorded-test-discord-" + std::wstring(Tag) + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-";
    }
} // namespace
#endif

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
        QCOMPARE(LaunchArguments::ProtocolCommand(QStringLiteral("C:\\Program Files\\Unrecorded\\Unrecorded.exe")),
                 QStringLiteral("\"C:\\Program Files\\Unrecorded\\Unrecorded.exe\" --url \"%1\""));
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
        // No cover, no video id, not the built-in id: no images, only the project button.
        QCOMPARE(A.keys(), (QStringList{"buttons", "details", "state", "timestamps", "type"}));
        QCOMPARE(A.value("buttons").toArray().size(), 1);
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

    /**
     * ADR-0233: an empty setting means Unrecorded's own application; only that one gets the art
     * asset keys (a user's own application has no such assets), and the small image follows pause.
     */
    void DiscordBuiltInApplicationAndAssets() {
        QCOMPARE(DiscordFrame::EffectiveClientId(QString()), QStringLiteral("1576545733358915775"));
        QCOMPARE(DiscordFrame::EffectiveClientId(QStringLiteral("   ")), QStringLiteral("1576545733358915775"));
        QCOMPARE(DiscordFrame::EffectiveClientId(QStringLiteral(" 123456789012345678 ")), QStringLiteral("123456789012345678"));
        QVERIFY(DiscordFrame::IsValidClientId(DiscordFrame::BuiltInClientId.toString()));
        QVERIFY(DiscordFrame::IsBuiltInClientId(QStringLiteral("1576545733358915775")));
        QVERIFY(!DiscordFrame::IsBuiltInClientId(QStringLiteral("123456789012345678")));

        DiscordActivity Playing{QStringLiteral("Song"), QStringLiteral("Artist"), 1000, 181000};
        const auto ActivityOf = [](const DiscordActivity& A, bool bAssets) {
            return QJsonDocument::fromJson(DiscordFrame::SetActivityJson(1, A, "n", bAssets)).object().value("args").toObject().value("activity").toObject();
        };
        const QJsonObject WithArt = ActivityOf(Playing, true);
        QCOMPARE(WithArt.value("type").toInt(), 2);
        const QJsonObject Assets = WithArt.value("assets").toObject();
        QCOMPARE(Assets.keys(), (QStringList{"large_image", "large_text", "small_image", "small_text"}));
        QCOMPARE(Assets.value("large_image").toString(), QStringLiteral("unrecorded"));
        QCOMPARE(Assets.value("small_image").toString(), QStringLiteral("playing"));
        QCOMPARE(Assets.value("large_text").toString(), QStringLiteral("Unrecorded"));
        DiscordActivity Paused = Playing;
        Paused.bPaused = true;
        QCOMPARE(ActivityOf(Paused, true).value("assets").toObject().value("small_image").toString(), QStringLiteral("paused"));
        QVERIFY(!ActivityOf(Playing, false).contains("assets"));

        // ADR-0233: the cover (YouTube hosts only) with the album on hover, and the track button.
        DiscordActivity Full = Playing;
        Full.Album = QStringLiteral("Album");
        Full.ArtworkUrl = QStringLiteral("https://lh3.googleusercontent.com/abc=w544-h544");
        Full.VideoId = QStringLiteral("dQw4w9WgXcQ");
        const QJsonObject Rich = ActivityOf(Full, false); // a user's own application: cover yes, badges no
        QCOMPARE(Rich.value("assets").toObject().value("large_image").toString(), Full.ArtworkUrl);
        QCOMPARE(Rich.value("assets").toObject().value("large_text").toString(), QStringLiteral("Album"));
        QVERIFY(!Rich.value("assets").toObject().contains("small_image"));
        const QJsonArray Buttons = Rich.value("buttons").toArray();
        QCOMPARE(Buttons.size(), 2);
        QCOMPARE(Buttons.at(0).toObject().value("url").toString(), QStringLiteral("https://music.youtube.com/watch?v=dQw4w9WgXcQ"));
        QCOMPARE(Buttons.at(1).toObject().value("url").toString(), QStringLiteral("https://github.com/UnsignedCoder/unrecorded"));
        for (const QJsonValue& B : Buttons) {
            QVERIFY(B.toObject().value("label").toString().size() <= DiscordFrame::MaxButtonLabelLength);
        }

        // Untrusted values never reach Discord: other hosts, http, user info, ports, odd ids.
        QVERIFY(DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://i.ytimg.com/vi/x/hq.jpg")));
        QVERIFY(DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://yt3.ggpht.com/x")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("http://lh3.googleusercontent.com/x")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://evil.example/x.googleusercontent.com")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://evilgoogleusercontent.com/x")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://a@lh3.googleusercontent.com/x")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://lh3.googleusercontent.com:8443/x")));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("https://lh3.googleusercontent.com/") + QString(300, u'a')));
        QVERIFY(!DiscordFrame::IsAllowedArtworkUrl(QStringLiteral("file:///C:/x.png")));
        QVERIFY(!DiscordFrame::IsValidVideoId(QStringLiteral("dQw4w9WgXc")));
        QVERIFY(!DiscordFrame::IsValidVideoId(QStringLiteral("dQw4w9WgX&a")));
        DiscordActivity Bad = Playing;
        Bad.ArtworkUrl = QStringLiteral("https://evil.example/x.png");
        Bad.VideoId = QStringLiteral("x&list=1abc");
        const QJsonObject Safe = ActivityOf(Bad, false);
        QVERIFY(!Safe.contains("assets"));
        QCOMPARE(Safe.value("buttons").toArray().size(), 1);
    }

    /** M9-06 policy: only a same-session server whose image is validly signed by exactly "Discord Inc." is trusted. */
    void DiscordServerPolicyTrustsOnlyDiscordSignedServers() {
        DiscordServerIdentity Discord;
        Discord.bSameSession = true;
        Discord.ProcessId = 1234;
        Discord.ImageName = QStringLiteral("Discord.exe");
        Discord.Signature = DiscordSignature::Valid;
        Discord.SignerOrganization = QStringLiteral("Discord Inc.");
        QVERIFY(DiscordFrame::IsTrustedServer(Discord));
        auto With = [&](auto Change) {
            DiscordServerIdentity Copy = Discord;
            Change(Copy);
            return DiscordFrame::IsTrustedServer(Copy);
        };
        // Revocation data unavailable offline still trusts a verified chain; PTB/Canary share the signer.
        QVERIFY(With([](DiscordServerIdentity& S) { S.Signature = DiscordSignature::RevocationUnknown; }));
        QVERIFY(With([](DiscordServerIdentity& S) { S.ImageName = QStringLiteral("DiscordCanary.exe"); }));
        // Trust failures.
        QVERIFY(!With([](DiscordServerIdentity& S) { S.Signature = DiscordSignature::Unsigned; }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.Signature = DiscordSignature::Invalid; }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.Signature = DiscordSignature::Revoked; }));
        // Another session, even with Discord's signature.
        QVERIFY(!With([](DiscordServerIdentity& S) { S.bSameSession = false; }));
        // Anyone else's signature, look-alikes included.
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization.clear(); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("Microsoft Corporation"); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("Discord Inc"); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("discord inc."); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("Discord Inc. "); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("Discord Inc.​"); }));
        QVERIFY(!With([](DiscordServerIdentity& S) { S.SignerOrganization = QStringLiteral("Not Discord Inc."); }));
    }

    // --- 9.1 / 9.4 state mapping ---

    /**
     * 14.3.1 (ADR-0330): Android's media session maps the engine snapshot with
     * PlaybackSessionState, the Qt-free twin of MediaSessionState. Both give the same status for
     * every player state, as the PlayerBridge names it.
     */
    void PlaybackSessionStateMatchesMediaSessionState() {
        const QVariantMap Track{{"videoId", "dQw4w9WgXcQ"}, {"title", "Song"}};
        for (const PlayerState State : {PlayerState::Idle, PlayerState::Loading, PlayerState::Buffering, PlayerState::Playing, PlayerState::Paused,
                                        PlayerState::Ended, PlayerState::Error}) {
            PlaybackSnapshot Snapshot;
            QueueItem Item;
            Item.Song.VideoId = "dQw4w9WgXcQ";
            Snapshot.Current = Item;
            Snapshot.State = State;
            const auto Desktop = MediaSessionState::FromPlayer(Convert::StateName(State), Track, 0, 0);
            const auto Android = PlaybackSessionState::FromSnapshot(Snapshot, false, false);
            QCOMPARE(static_cast<int>(Android.PlaybackStatus), static_cast<int>(Desktop.PlaybackStatus));
        }
        QCOMPARE(static_cast<int>(PlaybackSessionState::FromSnapshot({}, false, false).PlaybackStatus),
                 static_cast<int>(MediaSessionState::FromPlayer("idle", {}, 0, 0).PlaybackStatus));
    }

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
        const std::wstring Exe = L"C:\\Program Files\\Unrecorded\\Unrecorded.exe";
        QVERIFY(!Registry.GetProtocolCommand());
        QVERIFY(Registry.RegisterProtocol(Exe));
        QCOMPARE(QString::fromStdWString(*Registry.GetProtocolCommand()), QStringLiteral("\"C:\\Program Files\\Unrecorded\\Unrecorded.exe\" --url \"%1\""));
        QVERIFY(!Registry.RegisterProtocol(L"C:\\x\" --evil \"y.exe")); // a quote can't get into the command
        QVERIFY(Registry.EnableAutostart(Exe));
        QCOMPARE(QString::fromStdWString(*Registry.GetAutostartCommand()), QStringLiteral("\"C:\\Program Files\\Unrecorded\\Unrecorded.exe\" --autostart"));
        QVERIFY(Registry.UnregisterProtocol());
        QVERIFY(Registry.DisableAutostart());
        QVERIFY(!Registry.GetProtocolCommand());
        QVERIFY(!Registry.GetAutostartCommand());
        QVERIFY(Registry.UnregisterProtocol()); // idempotent
        QVERIFY(Registry.DisableAutostart());
        // ADR-0238: a REG_EXPAND_SZ value counts as absent, never as an expanded REG_SZ.
        {
            HKEY Key = nullptr;
            QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, (Root + L"\\Run").c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &Key, nullptr), ERROR_SUCCESS);
            const std::wstring Expandable = L"%SystemRoot%\\x.exe --autostart";
            QCOMPARE(RegSetValueExW(Key, ShellRegistration::RunValueName, 0, REG_EXPAND_SZ, reinterpret_cast<const BYTE*>(Expandable.c_str()),
                                    static_cast<DWORD>((Expandable.size() + 1) * sizeof(wchar_t))),
                     ERROR_SUCCESS);
            RegCloseKey(Key);
            QVERIFY(!Registry.GetAutostartCommand());
            QVERIFY(Registry.DisableAutostart());
        }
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
     * 9.6 against a stand-in Discord on a test-only pipe name: handshake with the configured id,
     * READY, then a SET_ACTIVITY with only title, artist and timestamps. The stand-in (this
     * unsigned test exe) would fail the M9-06 signer check, so this test explicitly allow-lists
     * it through DiscordPresenceOptions::VerifyServer; the real Discord pipes are never touched.
     */
    void DiscordPresenceSpeaksTheIpcProtocol() {
        const std::wstring Base = TestPipeBase(L"speaks");
        HANDLE Server = CreateNamedPipeW((Base + L"0").c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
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
        std::atomic<int> Verified{0};
        {
            DiscordPresenceOptions Options;
            Options.PipeBaseName = Base;
            Options.VerifyServer = [&](void*) { ++Verified; return true; }; // test-only allow-list of the stand-in
            DiscordPresence Presence([&](DiscordPresence::Status S) { if (S == DiscordPresence::Status::Connected) ++Connected; }, Options);
            Presence.SetActivity(DiscordActivity{QStringLiteral("Probe Song"), QStringLiteral("Probe Artist"), 1000, 2000});
            Presence.Configure(true, QStringLiteral("123456789012345678"));
            QTRY_VERIFY_WITH_TIMEOUT(bDone.load(), 10000);
        }
        Fake.join();
        CloseHandle(Server);
        QCOMPARE(Connected.load(), 1);
        QVERIFY(Verified.load() >= 1); // the verifier ran before the handshake reached the server
        QCOMPARE(QJsonDocument::fromJson(Handshake).object().value("client_id").toString(), QStringLiteral("123456789012345678"));
        const QJsonObject Sent = QJsonDocument::fromJson(Activity).object();
        QCOMPARE(Sent.value("cmd").toString(), QStringLiteral("SET_ACTIVITY"));
        const QJsonObject A = Sent.value("args").toObject().value("activity").toObject();
        QCOMPARE(A.value("details").toString(), QStringLiteral("Probe Song"));
        QCOMPARE(A.value("state").toString(), QStringLiteral("Probe Artist"));
        // No cover, no video id, not the built-in id: no images, only the project button.
        QCOMPARE(A.keys(), (QStringList{"buttons", "details", "state", "timestamps", "type"}));
        QCOMPARE(A.value("buttons").toArray().size(), 1);
    }

    /**
     * M9-06 with the real check: a stand-in server that isn't signed by Discord (this unsigned
     * test exe) is refused before anything is written. The server sees the client connect, reads
     * zero bytes and then the hang-up; the status never becomes Connected.
     */
    void DiscordPresenceRefusesAnUnverifiedServer() {
        const std::wstring Base = TestPipeBase(L"refuses");
        HANDLE Server = CreateNamedPipeW((Base + L"0").c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr);
        QVERIFY(Server != INVALID_HANDLE_VALUE);
        HANDLE Event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        QVERIFY(Event);
        std::atomic<bool> bClientCame{false};
        std::atomic<bool> bHungUp{false};
        std::atomic<bool> bDone{false};
        std::atomic<unsigned long> BytesSeen{0};
        std::thread Fake([&] {
            // Wait (at most 10 s) for the client, overlapped so the test can't hang.
            OVERLAPPED Accept{};
            Accept.hEvent = Event;
            bool bConnected = ConnectNamedPipe(Server, &Accept) != FALSE;
            if (!bConnected) {
                const DWORD Error = GetLastError();
                DWORD Ignored = 0;
                if (Error == ERROR_PIPE_CONNECTED) {
                    bConnected = true;
                } else if (Error == ERROR_IO_PENDING) {
                    if (WaitForSingleObject(Event, 10000) == WAIT_OBJECT_0) {
                        bConnected = GetOverlappedResult(Server, &Accept, &Ignored, FALSE) != FALSE;
                    } else {
                        CancelIoEx(Server, &Accept);
                        GetOverlappedResult(Server, &Accept, &Ignored, TRUE);
                    }
                }
            }
            bClientCame = bConnected;
            // Read for up to 3 s: an unverified server must get nothing at all, then the hang-up.
            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (bConnected && std::chrono::steady_clock::now() < Deadline) {
                char Buffer[256];
                DWORD Got = 0;
                OVERLAPPED Io{};
                ResetEvent(Event);
                Io.hEvent = Event;
                if (ReadFile(Server, Buffer, sizeof(Buffer), &Got, &Io)) {
                    BytesSeen += Got;
                    continue;
                }
                DWORD Error = GetLastError();
                if (Error == ERROR_IO_PENDING) {
                    const auto Left = std::chrono::duration_cast<std::chrono::milliseconds>(Deadline - std::chrono::steady_clock::now()).count();
                    if (WaitForSingleObject(Event, static_cast<DWORD>(std::max<long long>(Left, 0))) != WAIT_OBJECT_0) {
                        CancelIoEx(Server, &Io);
                    }
                    if (GetOverlappedResult(Server, &Io, &Got, TRUE)) {
                        BytesSeen += Got;
                        continue;
                    }
                    Error = GetLastError();
                }
                bHungUp = Error == ERROR_BROKEN_PIPE;
                break;
            }
            bDone = true;
        });
        std::atomic<int> Connected{0};
        {
            DiscordPresenceOptions Options;
            Options.PipeBaseName = Base; // the default (real) verifier
            DiscordPresence Presence([&](DiscordPresence::Status S) { if (S == DiscordPresence::Status::Connected) ++Connected; }, Options);
            Presence.SetActivity(DiscordActivity{QStringLiteral("Probe Song"), QStringLiteral("Probe Artist"), 1000, 2000});
            Presence.Configure(true, QStringLiteral("123456789012345678"));
            (void)QTest::qWaitFor([&] { return bDone.load(); }, 20000); // checked below, after the join
        }
        Fake.join();
        CloseHandle(Event);
        CloseHandle(Server);
        QVERIFY(bClientCame.load());
        QCOMPARE(BytesSeen.load(), 0ul);
        QVERIFY(bHungUp.load());
        QCOMPARE(Connected.load(), 0);
    }

    /** IdentifyServer reads the server process through the pipe: our session, our image, unsigned (this test exe). */
    void DiscordIdentifyServerReadsTheServerProcess() {
        const std::wstring Name = TestPipeBase(L"identify") + L"0";
        HANDLE Server = CreateNamedPipeW(Name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 0, nullptr);
        QVERIFY(Server != INVALID_HANDLE_VALUE);
        HANDLE Client = CreateFileW(Name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        const bool bOpened = Client != INVALID_HANDLE_VALUE;
        DiscordServerIdentity Seen;
        if (bOpened) {
            Seen = DiscordPresence::IdentifyServer(Client);
            CloseHandle(Client);
        }
        CloseHandle(Server);
        QVERIFY(bOpened);
        QVERIFY(Seen.bSameSession);
        QCOMPARE(Seen.ProcessId, static_cast<std::uint32_t>(GetCurrentProcessId()));
        QCOMPARE(Seen.ImageName.toLower(), QStringLiteral("ytm_platform_tests.exe"));
        QCOMPARE(Seen.Signature, DiscordSignature::Unsigned);
        QVERIFY(Seen.SignerOrganization.isEmpty());
        QVERIFY(!DiscordFrame::IsTrustedServer(Seen));
    }

    /**
     * ADR-0210: the shell (and its router) is created after the window, so a link that arrives
     * first (the launch link, a second launch's) waits for it instead of being lost.
     */
    void LinksBeforeTheShellWaitForItsRouter() {
        PlayerBridge Player(nullptr);
        SettingsBridge Settings({}, nullptr);
        WindowsIntegration Desktop(&Player, &Settings);
        QSignalSpy Routes(&Desktop, &WindowsIntegration::openRoute);
        QSignalSpy Toasts(&Desktop, &WindowsIntegration::toast);
        QVERIFY(Desktop.openLink(QStringLiteral("https://music.youtube.com/browse/MPREb_gOH2W19dUkg")));
        QVERIFY(Desktop.openLink(QStringLiteral("https://music.youtube.com/channel/not-a-channel"))); // ours, but refused: a toast
        QCOMPARE(Routes.count(), 0);
        QCOMPARE(Toasts.count(), 0);
        Desktop.routesReady();
        QCOMPARE(Routes.count(), 1);
        QCOMPARE(Routes.at(0).at(0).toString(), QStringLiteral("album"));
        QCOMPARE(Routes.at(0).at(1).toMap().value("browseId").toString(), QStringLiteral("MPREb_gOH2W19dUkg"));
        QCOMPARE(Toasts.count(), 1); // in the order they came
        QVERIFY(Desktop.openLink(QStringLiteral("https://music.youtube.com/channel/UCuAXFkgsw1L7xaCfnd5JJOw")));
        QCOMPARE(Routes.count(), 2); // at once from now on
        QCOMPARE(Routes.at(1).at(0).toString(), QStringLiteral("artist"));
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
