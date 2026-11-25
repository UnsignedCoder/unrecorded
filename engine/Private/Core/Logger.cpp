//
// Created by HX on 11/2/2025.
//

#include "engine/Public/Core/Logger.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <regex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace unsignedhx {

std::string_view LogLevelToString(const LogLevel Level) {
    switch (Level) {
        case LogLevel::Trace:    return "TRACE";
        case LogLevel::Debug:    return "DEBUG";
        case LogLevel::Info:     return "INFO ";
        case LogLevel::Warning:  return "WARN ";
        case LogLevel::Error:    return "ERROR";
        case LogLevel::Critical: return "CRIT ";
    }
    return "?????";
}

LogCategory::LogCategory(const char* InName, const LogLevel InMinimumLevel)
    : Name(InName), MinimumLevel(InMinimumLevel) {
    Logger::GetLogger().RegisterCategory(*this);
}

Logger& Logger::GetLogger() {
    static Logger Instance;
    return Instance;
}

Logger::~Logger() {
    std::scoped_lock Lock(Mutex);
    if (LogFile.is_open()) {
        LogFile.flush();
        LogFile.close();
    }
}

void Logger::RegisterCategory(LogCategory& Category) {
    std::scoped_lock Lock(Mutex);
    Categories.push_back(&Category);
}

bool Logger::EnableFileOutput(const std::filesystem::path& InLogDirectory, const std::uintmax_t InMaxBytesPerFile, const int InMaxFiles) {
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::create_directories(InLogDirectory, Ec);
    if (Ec) {
        return false;
    }

    LogDirectory = InLogDirectory;
    MaxBytesPerFile = std::max<std::uintmax_t>(InMaxBytesPerFile, 64 * 1024);
    MaxFiles = std::max(InMaxFiles, 1);

    if (LogFile.is_open()) {
        LogFile.close();
    }

    // Keep the previous session's log (it may hold a crash) instead of appending to it.
    if (std::filesystem::exists(LogDirectory / "ytm.log", Ec) && std::filesystem::file_size(LogDirectory / "ytm.log", Ec) > 0) {
        RotateFiles();
    }

    LogFile.open(LogDirectory / "ytm.log", std::ios::out | std::ios::trunc | std::ios::binary);
    CurrentFileBytes = 0;
    return LogFile.is_open();
}

void Logger::RotateFiles() {
    std::error_code Ec;
    if (LogFile.is_open()) {
        LogFile.close();
    }

    // Shift ytm.(N-1).log -> ytm.N.log ... ytm.1.log -> ytm.2.log, dropping the oldest.
    std::filesystem::remove(LogDirectory / std::format("ytm.{}.log", MaxFiles), Ec);
    for (int Index = MaxFiles - 1; Index >= 1; --Index) {
        const auto From = LogDirectory / std::format("ytm.{}.log", Index);
        if (std::filesystem::exists(From, Ec)) {
            std::filesystem::rename(From, LogDirectory / std::format("ytm.{}.log", Index + 1), Ec);
        }
    }
    std::filesystem::rename(LogDirectory / "ytm.log", LogDirectory / "ytm.1.log", Ec);
}

void Logger::SetConsoleOutput(const bool bEnabled) {
    bConsoleOutput.store(bEnabled, std::memory_order_relaxed);
}

bool Logger::SetCategoryLevel(const std::string_view CategoryName, const LogLevel Level) {
    std::scoped_lock Lock(Mutex);
    for (LogCategory* Category : Categories) {
        if (CategoryName == Category->Name) {
            Category->MinimumLevel.store(Level, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool Logger::SetCategoryEnabled(const std::string_view CategoryName, const bool bEnabled) {
    std::scoped_lock Lock(Mutex);
    for (LogCategory* Category : Categories) {
        if (CategoryName == Category->Name) {
            Category->bEnabled.store(bEnabled, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

std::vector<std::string> Logger::GetCategoryNames() const {
    std::scoped_lock Lock(Mutex);
    std::vector<std::string> Names;
    Names.reserve(Categories.size());
    for (const LogCategory* Category : Categories) {
        Names.emplace_back(Category->Name);
    }
    return Names;
}

std::string Logger::Redact(const std::string_view Text) {
    // Cheap pre-check so the regex pass only runs on messages that could hold a secret;
    // most Trace/Debug lines never touch it.
    static constexpr std::array<std::string_view, 12> Triggers = {
        "SID", "PSID", "APISID", "__Secure", "LOGIN_INFO", "uthorization", "token", "Token",
        "visitorData", "VISITOR", "Cookie", "cookie"};
    const bool bMightContainSecret = std::ranges::any_of(Triggers, [Text](std::string_view Trigger) {
        return Text.find(Trigger) != std::string_view::npos;
    });
    if (!bMightContainSecret) {
        return std::string(Text);
    }

    // Static regexes: compiled once, std::regex is safe for concurrent const use.
    // 1) cookie pairs: NAME=value up to ; or whitespace
    static const std::regex CookiePair(
        R"(((?:__Secure-[0-9A-Za-z_-]+|[A-Z]*SID[A-Z0-9_]*|[A-Z]*APISID|LOGIN_INFO|VISITOR_INFO1_LIVE|VISITOR_PRIVACY_METADATA|SIDCC|NID)\s*=\s*)[^;\s"]+)");
    // 2) Authorization header values (SAPISIDHASH, Bearer, ...)
    static const std::regex AuthHeader(R"(([Aa]uthorization\s*[:=]\s*"?)[^"\r\n]+)");
    // 3) JSON fields that carry tokens
    static const std::regex JsonToken(
        R"#(("(?:access_token|refresh_token|id_token|poToken|po_token|visitorData|token|SAPISID|cookie|Cookie)"\s*:\s*")[^"]*")#");

    std::string Result(Text);
    Result = std::regex_replace(Result, CookiePair, "$1<redacted>");
    Result = std::regex_replace(Result, AuthHeader, "$1<redacted>");
    Result = std::regex_replace(Result, JsonToken, "$1<redacted>\"");
    return Result;
}

void Logger::Log(const LogCategory& Category, const LogLevel Level, const std::string_view Message) {
    // ISO-8601 UTC with millisecond precision — replaces the old ctime() output, which
    // embedded a trailing newline inside the brackets.
    const auto Now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const std::string Line = std::format("[{:%FT%T}Z][{}][{}] {}\n", Now, LogLevelToString(Level), Category.Name, Redact(Message));

    std::scoped_lock Lock(Mutex);

    if (bConsoleOutput.load(std::memory_order_relaxed)) {
#ifdef _WIN32
        const HANDLE ConsoleHandle = GetStdHandle(STD_OUTPUT_HANDLE);
        // Same colour scheme as the original logger, extended to the new levels:
        // 8=DarkGray, 11=Cyan, 10=Green, 6=Yellow, 12=Red, 79=White on Red, 7=LightGray (default)
        WORD Colour = 7;
        switch (Level) {
            case LogLevel::Trace:    Colour = 8;  break;
            case LogLevel::Debug:    Colour = 11; break;
            case LogLevel::Info:     Colour = 10; break;
            case LogLevel::Warning:  Colour = 6;  break;
            case LogLevel::Error:    Colour = 12; break;
            case LogLevel::Critical: Colour = 79; break;
        }
        SetConsoleTextAttribute(ConsoleHandle, Colour);
        std::cout << Line;
        SetConsoleTextAttribute(ConsoleHandle, 7);
        // Visible in the debugger output window even for the windowed (no console) app.
        OutputDebugStringA(Line.c_str());
#else
        std::cout << Line;
#endif
    }

    if (LogFile.is_open()) {
        LogFile << Line;
        CurrentFileBytes += Line.size();
        if (Level >= LogLevel::Error) {
            // Errors are what we read after a crash, so don't leave them in the buffer.
            LogFile.flush();
        }
        if (CurrentFileBytes >= MaxBytesPerFile) {
            RotateFiles();
            LogFile.open(LogDirectory / "ytm.log", std::ios::out | std::ios::trunc | std::ios::binary);
            CurrentFileBytes = 0;
        }
    }
}

void Logger::Flush() {
    std::scoped_lock Lock(Mutex);
    if (LogFile.is_open()) {
        LogFile.flush();
    }
}

} // namespace unsignedhx
