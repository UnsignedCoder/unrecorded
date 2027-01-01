#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "engine/Public/Core/LocalTime.h"
#include "engine/Public/Diagnostics/BundleRedactor.h"
#include "engine/Public/Diagnostics/DiagnosticBundle.h"
#include "engine/Public/Diagnostics/ZipWriter.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    /** A redactor for a made-up account and profile (never real data). */
    BundleRedactor MakeRedactor() {
        return BundleRedactor({{"Ada Lovelace", "@adalove42"}, "C:\\Users\\Ada L"});
    }

    /** Expects none of the secrets to survive in Out. */
    void ExpectGone(const std::string& Out, std::initializer_list<std::string_view> Secrets) {
        for (const std::string_view Secret : Secrets) {
            EXPECT_EQ(Out.find(Secret), std::string::npos) << "'" << Secret << "' survived in: " << Out;
        }
    }

    std::uint16_t Read16(const std::string& Data, std::size_t At) {
        return static_cast<std::uint16_t>(static_cast<std::uint8_t>(Data[At]) | (static_cast<std::uint8_t>(Data[At + 1]) << 8));
    }

    std::uint32_t Read32(const std::string& Data, std::size_t At) {
        return Read16(Data, At) | (static_cast<std::uint32_t>(Read16(Data, At + 2)) << 16);
    }

    /** Minimal reader: walks the central directory and returns name → data, checking CRCs and offsets. */
    std::map<std::string, std::string> ReadZip(const std::string& Zip) {
        std::map<std::string, std::string> Out;
        const std::size_t End = Zip.rfind(std::string("PK\x05\x06", 4));
        EXPECT_NE(End, std::string::npos);
        if (End == std::string::npos) {
            return Out;
        }
        const std::uint16_t Count = Read16(Zip, End + 10);
        std::size_t Cursor = Read32(Zip, End + 16);
        for (std::uint16_t Index = 0; Index < Count; ++Index) {
            EXPECT_EQ(Read32(Zip, Cursor), 0x02014b50u);
            const std::uint32_t Crc = Read32(Zip, Cursor + 16);
            const std::uint32_t Size = Read32(Zip, Cursor + 20);
            const std::uint16_t NameLength = Read16(Zip, Cursor + 28);
            const std::uint32_t Local = Read32(Zip, Cursor + 42);
            const std::string Name = Zip.substr(Cursor + 46, NameLength);
            EXPECT_EQ(Read32(Zip, Local), 0x04034b50u);
            EXPECT_EQ(Zip.substr(Local + 30, NameLength), Name);
            const std::string Data = Zip.substr(Local + 30 + Read16(Zip, Local + 26) + Read16(Zip, Local + 28), Size);
            EXPECT_EQ(ZipWriter::Crc32(Data), Crc) << Name;
            Out[Name] = Data;
            Cursor += 46 + NameLength;
        }
        return Out;
    }

    std::string ReadFile(const std::filesystem::path& Path) {
        std::ifstream In(Path, std::ios::binary);
        std::stringstream Text;
        Text << In.rdbuf();
        return Text.str();
    }

    void WriteFile(const std::filesystem::path& Path, const std::string& Text) {
        std::ofstream(Path, std::ios::binary) << Text;
    }
} // namespace

// --- Redaction ---

TEST(BundleRedactor, CookieHeadersInEveryShape) {
    const BundleRedactor Redactor = MakeRedactor();
    const std::string Out = Redactor.Redact(
        "Cookie: SAPISID=sapi-AAA/1; __Secure-3PSID=g.a000secretBBB; PREF=f6=8; YSC=yscCCC\n"
        "set-cookie: LOGIN_INFO=AFmmF2DDD; Path=/; Secure\n"
        "COOKIE:\tCONSENT=YES+EEE\n"
        "{\"Cookie\": \"VISITOR_INFO1_LIVE=FFF; SID=GGG\"}\n"
        "{\"cookie\":\"HHH \\\" still the cookie III\"}\n"
        "headers={'Cookie': 'NID=JJJ; foo=KKK'}\n");
    ExpectGone(Out, {"AAA", "BBB", "CCC", "DDD", "EEE", "FFF", "GGG", "HHH", "III", "JJJ", "KKK"});
    EXPECT_NE(Out.find("set-cookie: <redacted>"), std::string::npos) << Out;
}

TEST(BundleRedactor, AuthorizationSchemesAndTokenShapes) {
    const BundleRedactor Redactor = MakeRedactor();
    const std::string Out = Redactor.Redact(
        "authorization: SAPISIDHASH 1764000000_0123456789abcdefLLL\n"
        "\"Authorization\":\"SAPISID1PHASH 1764000000_MMM SAPISID3PHASH 1764000000_NNN\"\n"
        "sending Bearer ya29.a0AfB_OOO-ppp.qqq to the API\n"
        "stray token ya29.PPP_in_text and refresh 1//0gRRRRRRRRRRRRRRRRRRRRRRRR end\n"
        "Proxy-Authorization: Basic SSS=\n");
    ExpectGone(Out, {"LLL", "MMM", "NNN", "OOO", "PPP", "RRRR", "SSS"});
    EXPECT_NE(Out.find("end"), std::string::npos) << "redaction ate the rest of the line: " << Out;
    EXPECT_NE(Out.find("to the API"), std::string::npos) << Out;
}

TEST(BundleRedactor, VisitorDataAndTokensInJsonQueriesAndHeaders) {
    const BundleRedactor Redactor = MakeRedactor();
    const std::string Out = Redactor.Redact(
        "{\"context\":{\"client\":{\"visitorData\":\"CgtAAA%3D%3D\",\"hl\":\"en\"}}}\n"
        "x-goog-visitor-id: CgtBBB\n"
        "X-YouTube-Identity-Token: QUFFCCC\n"
        "GET /youtubei/v1/player?key=public&pot=MnDDD&visitorData=CgtEEE&alt=json\n"
        "{\"poToken\":\"MlFFF\",\"po_token\":\"MlGGG\",\"datasyncId\":\"1234HHH||\",\"DELEGATED_SESSION_ID\": 98765}\n"
        "refresh_token=1//III&access_token=ya29.JJJ\n"
        "{\"token\": \"KKK\"} pageToken=continuation-is-fine\n");
    ExpectGone(Out, {"AAA", "BBB", "CCC", "DDD", "EEE", "FFF", "GGG", "HHH", "III", "JJJ", "KKK", "98765"});
    EXPECT_NE(Out.find("\"hl\":\"en\""), std::string::npos) << "neighbouring fields must survive: " << Out;
    EXPECT_NE(Out.find("alt=json"), std::string::npos) << Out;
    EXPECT_NE(Out.find("pageToken=continuation-is-fine"), std::string::npos) << Out;
}

TEST(BundleRedactor, EmailsAccountNameAndHandle) {
    const BundleRedactor Redactor = MakeRedactor();
    const std::string Out = Redactor.Redact(
        "Signed in as Ada Lovelace (@adalove42), mail ada.lovelace+ytm@example.co.uk.\n"
        "ADA LOVELACE again, handle ADALOVE42 in capitals, link music.youtube.com/@adalove42/videos\n"
        "\"accountName\":\"Ada Lovelace\",\"channelHandle\":\"@AdaLove42\"\n"
        "contact: first.last@sub-domain.example.org; not an email: @adalove or user@localhost\n");
    ExpectGone(Out, {"Lovelace", "LOVELACE", "adalove42", "ADALOVE42", "AdaLove42", "ada.lovelace", "example.co.uk", "first.last", "example.org"});
    EXPECT_NE(Out.find("<account>"), std::string::npos);
    EXPECT_NE(Out.find("<email>."), std::string::npos) << "a sentence-ending dot is kept: " << Out;
    EXPECT_NE(Out.find("user@localhost"), std::string::npos) << "no TLD, not an e-mail: " << Out;
    EXPECT_NE(Out.find("@adalove "), std::string::npos) << "a different handle is left alone: " << Out;
}

TEST(BundleRedactor, ShortOrEmptyIdentifiersNeverEraseOrdinaryText) {
    const BundleRedactor Redactor({{"", "  ", "a", "@b", "Al"}, ""});
    const std::string Text = "A small line about a bat and Al's album.";
    EXPECT_EQ(Redactor.Redact(Text), Text);
}

TEST(BundleRedactor, IdentifiersMatchWholeWordsOnly) {
    const BundleRedactor Redactor({{"Max"}, ""});
    EXPECT_EQ(Redactor.Redact("Max played at maximum volume; MAX!"), "<account> played at maximum volume; <account>!");
}

TEST(BundleRedactor, ProfilePathsInEverySpelling) {
    const BundleRedactor Redactor = MakeRedactor();
    const std::string Out = Redactor.Redact(
        "Logs in C:\\Users\\Ada L\\AppData\\Roaming\\Unrecorded\\logs\n"
        "file:///c:/users/ada l/Music/track.flac\n"
        "{\"path\":\"C:\\\\Users\\\\Ada L\\\\AppData\\\\Local\\\\cache\"}\n"
        "another profile D:\\Users\\Bob\\x and E:/Users/carol/y and C:\\\\Users\\\\dave\\\\z\n"
        "not a path: version 6:Users and C:\\Program Files\\Unrecorded\n");
    ExpectGone(Out, {"Ada L", "ada l", "Bob", "carol", "dave"});
    EXPECT_NE(Out.find("%USERPROFILE%\\AppData\\Roaming\\Unrecorded\\logs"), std::string::npos) << Out;
    EXPECT_NE(Out.find("%USERPROFILE%/Music/track.flac"), std::string::npos) << Out;
    EXPECT_NE(Out.find("C:\\Program Files\\Unrecorded"), std::string::npos) << Out;
}

TEST(BundleRedactor, AndroidUserFoldersAreMasked) {
    const BundleRedactor Redactor({{}, ""});
    const std::string Out = Redactor.Redact(
        "db at /data/user/10/com.unsignedhx.unrecorded/no_backup/cookies.bin\n"
        "legacy /data/data/com.unsignedhx.unrecorded/files and /storage/emulated/0/Music/track.flac\n"
        "not ours: /data/local/tmp and /storage/self\n");
    ExpectGone(Out, {"/data/user/10", "com.unsignedhx.unrecorded", "/storage/emulated/0"});
    EXPECT_NE(Out.find("<app-data>/no_backup/cookies.bin"), std::string::npos) << Out;
    EXPECT_NE(Out.find("legacy <app-data>/files"), std::string::npos) << Out;
    EXPECT_NE(Out.find("<shared-storage>/Music/track.flac"), std::string::npos) << Out;
    EXPECT_NE(Out.find("not ours: /data/local/tmp and /storage/self"), std::string::npos) << Out;
}

TEST(BundleRedactor, HostileInputStaysLinearAndSafe) {
    const BundleRedactor Redactor = MakeRedactor();
    // Long runs that trip naive scanners: '=' floods, '@' floods, unterminated quotes, keys
    // with no value, a profile prefix repeated, and binary bytes.
    std::string Nasty;
    Nasty += std::string(200'000, '=');
    Nasty += std::string(200'000, '@');
    Nasty += "\"cookie\": \"never closed ";
    Nasty += std::string(200'000, 'A');
    Nasty += "\ntoken:";
    for (int Index = 0; Index < 20'000; ++Index) {
        Nasty += "C:\\Users\\";
    }
    Nasty += std::string("\x00\xff\xfe SAPISID=\x01secret", 20);
    const auto Start = std::chrono::steady_clock::now();
    const std::string Out = Redactor.Redact(Nasty);
    const auto Elapsed = std::chrono::steady_clock::now() - Start;
    EXPECT_LT(Elapsed, std::chrono::seconds(10)) << "redaction must stay linear";
    EXPECT_EQ(Out.find(std::string(1000, 'A')), std::string::npos) << "the unterminated cookie value must be masked";
    EXPECT_EQ(Out.find("secret"), std::string::npos);
}

// --- Zip ---

TEST(ZipWriter, Crc32MatchesTheStandardCheckValue) {
    EXPECT_EQ(ZipWriter::Crc32("123456789"), 0xCBF43926u);
    EXPECT_EQ(ZipWriter::Crc32(""), 0u);
}

TEST(ZipWriter, WritesAnArchiveThatReadsBack) {
    ZipWriter Zip(0x5000, 0x5B7A);
    ASSERT_TRUE(Zip.Add("README.txt", "hello\n"));
    ASSERT_TRUE(Zip.Add("logs/ytm.log", std::string(100'000, 'x') + "end"));
    ASSERT_TRUE(Zip.Add("crashes/cafe.txt", ""));
    Result<std::string> Archive = Zip.Finish();
    ASSERT_TRUE(Archive);
    const auto Files = ReadZip(*Archive);
    ASSERT_EQ(Files.size(), 3u);
    EXPECT_EQ(Files.at("README.txt"), "hello\n");
    EXPECT_EQ(Files.at("logs/ytm.log").size(), 100'003u);
    EXPECT_EQ(Files.at("crashes/cafe.txt"), "");
    EXPECT_FALSE(Zip.Finish()) << "a finished writer refuses more work";
}

TEST(ZipWriter, RefusesNamesThatCouldEscapeOnExtraction) {
    ZipWriter Zip(0, 0x21);
    for (const char* Bad : {"", "/abs.txt", "..", "../up.txt", "a/../../up.txt", "a/..", "C:/x.txt", "dir\\x.txt", "dir/"}) {
        EXPECT_FALSE(Zip.Add(Bad, "x")) << Bad;
    }
    ASSERT_TRUE(Zip.Add("ok.txt", "x"));
    EXPECT_FALSE(Zip.Add("ok.txt", "again")) << "duplicates are refused";
}

#ifdef _WIN32
// Windows' own tar (libarchive) as an independent reader, when present.
TEST(ZipWriter, WindowsTarExtractsIt) {
    char* SystemRoot = nullptr;
    std::size_t Length = 0;
    const std::string Root = (_dupenv_s(&SystemRoot, &Length, "SystemRoot") == 0 && SystemRoot) ? std::string(SystemRoot) : std::string("C:\\Windows");
    std::free(SystemRoot);
    const std::filesystem::path Tar = std::filesystem::path(Root) / "System32" / "tar.exe";
    if (!std::filesystem::exists(Tar)) {
        GTEST_SKIP() << "no tar.exe";
    }
    const std::filesystem::path Dir = Testing::TestTempDir("ytm-zip-tar-test");
    std::error_code Ec;
    std::filesystem::remove_all(Dir, Ec);
    std::filesystem::create_directories(Dir / "out");
    ZipWriter Zip(0x5000, 0x5B7A);
    ASSERT_TRUE(Zip.Add("logs/ytm.log", "line one\nline two\n"));
    ASSERT_TRUE(Zip.Add("about.txt", "Engine: test\n"));
    Result<std::string> Archive = Zip.Finish();
    ASSERT_TRUE(Archive);
    WriteFile(Dir / "t.zip", *Archive);
    const std::string Command = "\"\"" + Tar.string() + "\" -xf \"" + (Dir / "t.zip").string() + "\" -C \"" + (Dir / "out").string() + "\"\"";
    ASSERT_EQ(std::system(Command.c_str()), 0);
    EXPECT_EQ(ReadFile(Dir / "out" / "logs" / "ytm.log"), "line one\nline two\n");
    EXPECT_EQ(ReadFile(Dir / "out" / "about.txt"), "Engine: test\n");
    std::filesystem::remove_all(Dir, Ec);
}
#endif

// --- Bundle ---

TEST(DiagnosticBundle, TailStartsAtALineBoundary) {
    EXPECT_EQ(DiagnosticBundle::Tail("short", 100), "short");
    const std::string Tail = DiagnosticBundle::Tail("first line SAPISID=abc\nsecond\nthird\n", 16);
    EXPECT_EQ(Tail.find("SAPISID"), std::string::npos) << "a cut line must be dropped whole: " << Tail;
    EXPECT_NE(Tail.find("second\nthird\n"), std::string::npos) << Tail;
}

TEST(DiagnosticBundle, CollectsRedactedLogsAndCrashReports) {
    const std::filesystem::path Root = Testing::TestTempDir("ytm-bundle-test");
    std::error_code Ec;
    std::filesystem::remove_all(Root, Ec);
    std::filesystem::create_directories(Root / "logs");
    std::filesystem::create_directories(Root / "out");
    WriteFile(Root / "logs" / "ytm.log", "[INFO] signed in as Ada Lovelace\nCookie: SAPISID=live-secret\n");
    WriteFile(Root / "logs" / "ytm.1.log", "[INFO] older session at C:\\Users\\Ada L\\AppData\n");
    WriteFile(Root / "logs" / "ytm.10.log", "tenth\n");
    WriteFile(Root / "logs" / "notes.log", "not ours\n");
    WriteFile(Root / "logs" / "cookies.bin", "never");
    for (int Index = 0; Index < 12; ++Index) {
        WriteFile(Root / "logs" / std::format("crash-202611{:02}-120000.txt", Index + 1), std::format("crash {} mail ada@example.com\n", Index));
    }
    DiagnosticBundle::Request Request;
    Request.LogsDir = Root / "logs";
    Request.OutputFolder = Root / "out";
    Request.About = {{"App", "1.2.3"}, {"Qt", "6.12.1"}, {"Operating system", DiagnosticBundle::OperatingSystem()}};
    Request.SettingsSummary = "audio.quality = high\ndiscord.client_id = <set>";
    Request.Redaction = {{"Ada Lovelace", "@adalove42"}, "C:\\Users\\Ada L"};
    Result<std::filesystem::path> Written = DiagnosticBundle::Write(Request);
    ASSERT_TRUE(Written) << Written.error().ToString();
    EXPECT_TRUE(Written->filename().string().starts_with("unrecorded-diagnostics-"));
    const auto Files = ReadZip(ReadFile(*Written));

    ASSERT_TRUE(Files.contains("README.txt"));
    ASSERT_TRUE(Files.contains("about.txt"));
    EXPECT_NE(Files.at("about.txt").find("Qt: 6.12.1"), std::string::npos);
#if defined(_WIN32)
    constexpr const char* OsPrefix = "Operating system: Windows 10.";
#elif defined(__ANDROID__)
    constexpr const char* OsPrefix = "Operating system: Android ";
#else
    constexpr const char* OsPrefix = "Operating system: ";
#endif
    EXPECT_NE(Files.at("about.txt").find(OsPrefix), std::string::npos) << Files.at("about.txt");
    EXPECT_NE(Files.at("about.txt").find("audio.quality = high"), std::string::npos);
    ASSERT_TRUE(Files.contains("logs/ytm.log"));
    ASSERT_TRUE(Files.contains("logs/ytm.1.log"));
    EXPECT_TRUE(Files.contains("logs/ytm.10.log"));
    EXPECT_FALSE(Files.contains("logs/notes.log"));
    for (const auto& [Name, Data] : Files) {
        EXPECT_EQ(Name.find("cookies"), std::string::npos) << "cookies.bin must never be bundled";
        ExpectGone(Data, {"live-secret", "Lovelace", "Ada L", "ada@example.com"});
    }
    EXPECT_NE(Files.at("logs/ytm.1.log").find("%USERPROFILE%\\AppData"), std::string::npos);
    int Crashes = 0;
    for (const auto& [Name, Data] : Files) {
        Crashes += Name.starts_with("crashes/") ? 1 : 0;
    }
    EXPECT_EQ(Crashes, static_cast<int>(DiagnosticBundle::MaxCrashReports));
    EXPECT_TRUE(Files.contains("crashes/crash-20261112-120000.txt")) << "newest first";
    EXPECT_FALSE(Files.contains("crashes/crash-20261101-120000.txt")) << "oldest dropped";

    // The name carries the local wall-clock time of Now (through the LocalTime seam).
    std::filesystem::remove_all(Root / "out", Ec);
    std::filesystem::create_directories(Root / "out");
    Request.Now = std::chrono::sys_days{std::chrono::year{2026} / 12 / 30} + std::chrono::hours{12} + std::chrono::minutes{34} + std::chrono::seconds{56};
    const auto Local = std::chrono::floor<std::chrono::seconds>(Request.Now) + std::chrono::minutes{LocalTime::UtcOffsetMinutes(Request.Now)};
    const auto LocalDay = std::chrono::floor<std::chrono::days>(Local);
    const std::chrono::year_month_day Date{LocalDay};
    const std::chrono::hh_mm_ss Clock{Local - LocalDay};
    const std::string Expected = std::format("unrecorded-diagnostics-{:04}{:02}{:02}-{:02}{:02}{:02}.zip", static_cast<int>(Date.year()),
                                             static_cast<unsigned>(Date.month()), static_cast<unsigned>(Date.day()), Clock.hours().count(),
                                             Clock.minutes().count(), Clock.seconds().count());
    Result<std::filesystem::path> Stamped = DiagnosticBundle::Write(Request);
    ASSERT_TRUE(Stamped) << Stamped.error().ToString();
    EXPECT_EQ(Stamped->filename().string(), Expected);

    Request.OutputFolder = Root / "missing";
    EXPECT_FALSE(DiagnosticBundle::Write(Request));
    std::filesystem::remove_all(Root, Ec);
}

TEST(DiagnosticBundle, MergesAndroidCrashDirNewestFirst) {
    // Android keeps the Java crash writer's and the exit-info reader's reports in files/crash
    // (ADR-0322); they join the logs folder's, by name (= time), and are redacted the same way.
    const std::filesystem::path Root = Testing::TestTempDir("ytm-bundle-crashdir");
    std::error_code Ec;
    std::filesystem::remove_all(Root, Ec);
    std::filesystem::create_directories(Root / "logs");
    std::filesystem::create_directories(Root / "crash");
    std::filesystem::create_directories(Root / "out");
    WriteFile(Root / "logs" / "crash-20261201-100000.txt", "native from logs\n");
    WriteFile(Root / "crash" / "crash-20261231-235959-java.txt", "java crash at /data/user/0/com.unsignedhub.unrecorded/files Cookie: SID=abc\n");
    WriteFile(Root / "crash" / "crash-20261230-120000-exit-native.txt", "exit\n");
    WriteFile(Root / "crash" / "exit-seen", "123");
    DiagnosticBundle::Request Request;
    Request.LogsDir = Root / "logs";
    Request.CrashDir = Root / "crash";
    Request.OutputFolder = Root / "out";
    Result<std::filesystem::path> Written = DiagnosticBundle::Write(Request);
    ASSERT_TRUE(Written) << Written.error().ToString();
    const auto Files = ReadZip(ReadFile(*Written));
    EXPECT_TRUE(Files.contains("crashes/crash-20261201-100000.txt"));
    ASSERT_TRUE(Files.contains("crashes/crash-20261231-235959-java.txt"));
    EXPECT_TRUE(Files.contains("crashes/crash-20261230-120000-exit-native.txt"));
    EXPECT_FALSE(Files.contains("crashes/exit-seen"));
    const std::string& Java = Files.at("crashes/crash-20261231-235959-java.txt");
    ExpectGone(Java, {"SID=abc", "com.unsignedhub.unrecorded/files"});
    EXPECT_NE(Java.find("<app-data>"), std::string::npos) << Java;

    // The same folder twice is read once.
    Request.CrashDir = Request.LogsDir;
    std::filesystem::remove_all(Root / "out", Ec);
    std::filesystem::create_directories(Root / "out");
    Written = DiagnosticBundle::Write(Request);
    ASSERT_TRUE(Written);
    int Crashes = 0;
    for (const auto& [Name, Data] : ReadZip(ReadFile(*Written))) {
        Crashes += Name.starts_with("crashes/") ? 1 : 0;
    }
    EXPECT_EQ(Crashes, 1);
    std::filesystem::remove_all(Root, Ec);
}
