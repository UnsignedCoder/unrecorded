#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "engine/Public/Core/Logger.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

YTM_DEFINE_LOG_CATEGORY(LogTestLogger, Info);

namespace {
    std::string ReadFile(const std::filesystem::path& Path) {
        std::ifstream File(Path, std::ios::binary);
        std::stringstream Buffer;
        Buffer << File.rdbuf();
        return Buffer.str();
    }

    std::filesystem::path FreshLogDir(const char* Name) {
        auto Dir = Testing::TestTempDir("ytm-logger-tests") / Name;
        std::filesystem::remove_all(Dir);
        return Dir;
    }
} // namespace

TEST(LoggerRedaction, MasksCookiePairs) {
    const std::string Out = Logger::Redact("Cookie: SAPISID=abc123secret; SID=xyz789; __Secure-3PAPISID=qqq; PREF=f6=40000000");
    EXPECT_EQ(Out.find("abc123secret"), std::string::npos);
    EXPECT_EQ(Out.find("xyz789"), std::string::npos);
    EXPECT_EQ(Out.find("qqq"), std::string::npos);
    EXPECT_NE(Out.find("SAPISID=<redacted>"), std::string::npos);
    EXPECT_NE(Out.find("PREF=f6=40000000"), std::string::npos) << "non-secret cookies stay readable";
}

TEST(LoggerRedaction, MasksAuthorizationHeader) {
    const std::string Out = Logger::Redact("Authorization: SAPISIDHASH 1700000000_deadbeefcafebabe");
    EXPECT_EQ(Out.find("deadbeef"), std::string::npos);
    EXPECT_NE(Out.find("<redacted>"), std::string::npos);
}

TEST(LoggerRedaction, MasksJsonTokenFields) {
    const std::string Out = Logger::Redact(R"({"poToken":"MnQ1234","visitorData":"Cgt4eXo","videoId":"dQw4w9WgXcQ"})");
    EXPECT_EQ(Out.find("MnQ1234"), std::string::npos);
    EXPECT_EQ(Out.find("Cgt4eXo"), std::string::npos);
    EXPECT_NE(Out.find("dQw4w9WgXcQ"), std::string::npos) << "ids that aren't secrets stay readable";
}

TEST(LoggerRedaction, EscapedQuoteInJsonTokenDoesNotLeakTail) {
    const std::string Out = Logger::Redact(R"({"token":"abc\"SECRETTAIL","videoId":"x"})");
    EXPECT_EQ(Out.find("SECRETTAIL"), std::string::npos) << Out;
    EXPECT_NE(Out.find(R"("videoId":"x")"), std::string::npos) << Out;
}

TEST(LoggerRedaction, MasksJsonAuthorizationField) {
    const std::string Out = Logger::Redact(R"({"Authorization": "SAPISIDHASH 123_abcdef"})");
    EXPECT_EQ(Out.find("abcdef"), std::string::npos) << Out;
}

// Regression (M0 security pass): the old std::regex redactor threw error_complexity on
// ~1000-char upper-case runs next to a trigger word, terminating the process.
TEST(LoggerRedaction, LongUppercaseRunsDoNotThrowAndStayFast) {
    const std::string Run(5000, 'A');
    const std::string Hostile = "token Cookie " + Run + "SID=secretvalue " + Run;
    std::string Out;
    EXPECT_NO_THROW(Out = Logger::Redact(Hostile));
    EXPECT_EQ(Out.find("secretvalue"), std::string::npos);

    std::string Huge;
    for (int Index = 0; Index < 14000; ++Index) {
        Huge += std::string(299, 'B') + " token ";
    }
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_NO_THROW((void)Logger::Redact(Huge));
    EXPECT_NO_THROW((void)Logger::Sanitise(Huge));
    EXPECT_LT(std::chrono::steady_clock::now() - Start, std::chrono::seconds(2)) << "redaction must be linear time";
}

TEST(LoggerSanitise, EscapesControlCharactersAndCapsLength) {
    const std::string Out = Logger::Sanitise("title\r\n[2026-01-01T00:00:00.000Z][CRIT ][LogCore] forged\x1b[31mred");
    EXPECT_EQ(Out.find('\n'), std::string::npos);
    EXPECT_EQ(Out.find('\r'), std::string::npos);
    EXPECT_EQ(Out.find('\x1b'), std::string::npos);
    EXPECT_NE(Out.find("\\r\\n"), std::string::npos) << Out;
    EXPECT_NE(Out.find("\\x1b"), std::string::npos) << Out;

    const std::string Long(Logger::MaxMessageBytes + 500, 'z');
    const std::string Capped = Logger::Sanitise(Long);
    EXPECT_LT(Capped.size(), Logger::MaxMessageBytes + 64);
    EXPECT_NE(Capped.find("[truncated 500 bytes]"), std::string::npos);
}

TEST(LoggerRedaction, LeavesPlainMessagesUntouched) {
    EXPECT_EQ(Logger::Redact("Playing 'Song' by Artist at 3:21"), "Playing 'Song' by Artist at 3:21");
}

TEST(LoggerCategory, LevelFilteringAndRuntimeOverride) {
    EXPECT_FALSE(LogTestLogger.ShouldLog(LogLevel::Debug));
    EXPECT_TRUE(LogTestLogger.ShouldLog(LogLevel::Info));
    EXPECT_TRUE(Logger::GetLogger().SetCategoryLevel("LogTestLogger", LogLevel::Trace));
    EXPECT_TRUE(LogTestLogger.ShouldLog(LogLevel::Trace));
    EXPECT_TRUE(Logger::GetLogger().SetCategoryEnabled("LogTestLogger", false));
    EXPECT_FALSE(LogTestLogger.ShouldLog(LogLevel::Critical));
    Logger::GetLogger().SetCategoryEnabled("LogTestLogger", true);
    Logger::GetLogger().SetCategoryLevel("LogTestLogger", LogLevel::Info);
    EXPECT_FALSE(Logger::GetLogger().SetCategoryLevel("NoSuchCategory", LogLevel::Info));
    EXPECT_EQ(Logger::GetLogger().GetCategoryLevel("LogTestLogger"), LogLevel::Info);
    EXPECT_FALSE(Logger::GetLogger().GetCategoryLevel("NoSuchCategory").has_value());
}

TEST(LoggerCategory, ArgumentsNotEvaluatedWhenFiltered) {
    int Evaluations = 0;
    auto Expensive = [&] { ++Evaluations; return 42; };
    YTM_LOG(LogTestLogger, Trace, "value {}", Expensive());
    EXPECT_EQ(Evaluations, 0);
}

TEST(LoggerFile, WritesIsoTimestampedRedactedLines) {
    Logger& Log = Logger::GetLogger();
    Log.SetConsoleOutput(false);
    const auto Dir = FreshLogDir("write");
    ASSERT_TRUE(Log.EnableFileOutput(Dir));
    YTM_LOG(LogTestLogger, Warning, "login cookie SAPISID={}", "topsecret");
    Log.Flush();

    const std::string Content = ReadFile(Dir / "ytm.log");
    EXPECT_NE(Content.find("[WARN ][LogTestLogger] login cookie SAPISID=<redacted>"), std::string::npos) << Content;
    EXPECT_EQ(Content.find("topsecret"), std::string::npos);
    // [YYYY-MM-DDTHH:MM:SS.mmmZ] with no embedded newline (the old ctime() bug)
    ASSERT_GE(Content.size(), 26u);
    EXPECT_EQ(Content[0], '[');
    EXPECT_EQ(Content[11], 'T');
    EXPECT_EQ(Content[24], 'Z');
    EXPECT_EQ(Content[25], ']');
    Log.SetConsoleOutput(true);
}

TEST(LoggerFile, RotatesPreviousSessionAndOversizedFiles) {
    Logger& Log = Logger::GetLogger();
    Log.SetConsoleOutput(false);
    const auto Dir = FreshLogDir("rotate");
    ASSERT_TRUE(Log.EnableFileOutput(Dir, 64 * 1024, 3));
    YTM_LOG(LogTestLogger, Info, "session one");
    Log.Flush();

    // New session: the old file moves to ytm.1.log.
    ASSERT_TRUE(Log.EnableFileOutput(Dir, 64 * 1024, 3));
    EXPECT_TRUE(std::filesystem::exists(Dir / "ytm.1.log"));
    EXPECT_NE(ReadFile(Dir / "ytm.1.log").find("session one"), std::string::npos);

    // Overflow 64KB several times: never more than MaxFiles rotated files.
    const std::string Filler(1024, 'x');
    for (int Index = 0; Index < 400; ++Index) {
        YTM_LOG(LogTestLogger, Info, "{}", Filler);
    }
    Log.Flush();
    EXPECT_TRUE(std::filesystem::exists(Dir / "ytm.3.log"));
    EXPECT_FALSE(std::filesystem::exists(Dir / "ytm.4.log"));
    Log.SetConsoleOutput(true);
}

TEST(LoggerThreads, ConcurrentLoggingProducesWholeLines) {
    Logger& Log = Logger::GetLogger();
    Log.SetConsoleOutput(false);
    const auto Dir = FreshLogDir("threads");
    ASSERT_TRUE(Log.EnableFileOutput(Dir));

    std::vector<std::jthread> Threads;
    for (int ThreadIndex = 0; ThreadIndex < 8; ++ThreadIndex) {
        Threads.emplace_back([ThreadIndex] {
            for (int Line = 0; Line < 200; ++Line) {
                YTM_LOG(LogTestLogger, Info, "thread {} line {}", ThreadIndex, Line);
            }
        });
    }
    Threads.clear();
    Log.Flush();

    std::istringstream Lines(ReadFile(Dir / "ytm.log"));
    std::string Line;
    int Count = 0;
    while (std::getline(Lines, Line)) {
        ++Count;
        EXPECT_EQ(Line.rfind("[", 0), 0u) << "interleaved line: " << Line;
    }
    EXPECT_EQ(Count, 8 * 200);
    Log.SetConsoleOutput(true);
}
