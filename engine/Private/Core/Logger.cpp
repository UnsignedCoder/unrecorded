//
// Created by HX on 11/2/2025.
//

#include "engine/Public/Core/Logger.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>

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
    CloseLiveFile();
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

    CloseLiveFile();

    // Keep the previous session's log (it may hold a crash) instead of appending to it.
    if (std::filesystem::exists(LogDirectory / "ytm.log", Ec) && std::filesystem::file_size(LogDirectory / "ytm.log", Ec) > 0) {
        RotateFiles();
    }

    return OpenLiveFile();
}

bool Logger::OpenLiveFile() {
    // Share read so the user (and the diagnostics bundle) can open the live log; share write so the
    // re-open below can take over the file object.
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(LogDirectory / "ytm.log", FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE);
    LogFile = UniqueFileHandle();
    if (File) {
        // Re-open the verified file object without DELETE access: readers that don't share delete
        // (the CRT's fopen, the diagnostics bundle) must still be able to open the live log.
        if (const HANDLE Reopened = ReOpenFile(static_cast<HANDLE>(File->Get()), FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
            Reopened != INVALID_HANDLE_VALUE) {
            LogFile = UniqueFileHandle(Reopened);
        }
    }
    CurrentFileBytes = 0;
    return static_cast<bool>(LogFile);
}

void Logger::FlushBuffer() {
    if (!LogFile || LogBuffer.empty()) {
        LogBuffer.clear();
        return;
    }
    std::string_view Pending = LogBuffer;
    while (!Pending.empty()) {
        DWORD Written = 0;
        const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Pending.size(), 1u << 20));
        if (!WriteFile(static_cast<HANDLE>(LogFile.Get()), Pending.data(), Chunk, &Written, nullptr) || Written == 0) {
            break; // disk full or similar: drop the buffer rather than grow without bound
        }
        Pending.remove_prefix(Written);
    }
    LogBuffer.clear();
}

void Logger::CloseLiveFile() {
    FlushBuffer();
    LogFile.Reset();
}

void Logger::RotateFiles() {
    std::error_code Ec;
    CloseLiveFile();

    // Shift ytm.(N-1).log -> ytm.N.log ... ytm.1.log -> ytm.2.log, dropping the oldest. Every
    // step is a SafeFs rename by handle: a planted link is refused or unlinked, never followed.
    std::filesystem::remove(LogDirectory / std::format("ytm.{}.log", MaxFiles), Ec); // removes a link itself, not its target
    for (int Index = MaxFiles - 1; Index >= 1; --Index) {
        const auto From = LogDirectory / std::format("ytm.{}.log", Index);
        if (std::filesystem::exists(std::filesystem::symlink_status(From, Ec))) {
            (void)SafeFs::Rename(From, LogDirectory / std::format("ytm.{}.log", Index + 1), true);
        }
    }
    (void)SafeFs::Rename(LogDirectory / "ytm.log", LogDirectory / "ytm.1.log", true);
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

std::optional<LogLevel> Logger::GetCategoryLevel(const std::string_view CategoryName) const {
    std::scoped_lock Lock(Mutex);
    for (const LogCategory* Category : Categories) {
        if (CategoryName == Category->Name) {
            return Category->MinimumLevel.load(std::memory_order_relaxed);
        }
    }
    return std::nullopt;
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

namespace {
    bool IsCookieNameChar(const char Character) {
        return (Character >= 'A' && Character <= 'Z') || (Character >= 'a' && Character <= 'z') ||
               (Character >= '0' && Character <= '9') || Character == '_' || Character == '-';
    }

    bool IsSpace(const char Character) {
        return Character == ' ' || Character == '\t';
    }

    /** True for cookie names that carry Google session credentials. */
    bool IsSecretCookieName(const std::string_view Name) {
        static constexpr std::array<std::string_view, 5> Exact = {
            "LOGIN_INFO", "VISITOR_INFO1_LIVE", "VISITOR_PRIVACY_METADATA", "SIDCC", "NID"};
        if (Name.starts_with("__Secure-")) {
            return true;
        }
        if (std::ranges::find(Exact, Name) != Exact.end()) {
            return true;
        }
        // SID, HSID, SSID, APISID, SAPISID, PSIDTS, ...: an upper-case token containing "SID".
        const bool bUpperToken = std::ranges::all_of(Name, [](char C) { return (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_'; });
        return bUpperToken && Name.find("SID") != std::string_view::npos;
    }

    /** Case-insensitive ASCII find. */
    std::size_t FindInsensitive(const std::string_view Haystack, const std::string_view Needle, const std::size_t From) {
        if (Needle.empty() || Haystack.size() < Needle.size()) {
            return std::string_view::npos;
        }
        for (std::size_t Index = From; Index + Needle.size() <= Haystack.size(); ++Index) {
            bool bMatch = true;
            for (std::size_t Offset = 0; Offset < Needle.size(); ++Offset) {
                const auto Lower = [](char C) { return (C >= 'A' && C <= 'Z') ? static_cast<char>(C - 'A' + 'a') : C; };
                if (Lower(Haystack[Index + Offset]) != Lower(Needle[Offset])) {
                    bMatch = false;
                    break;
                }
            }
            if (bMatch) {
                return Index;
            }
        }
        return std::string_view::npos;
    }

    /** Replaces Text[Begin, End) with "<redacted>" by recording a mask range. */
    struct MaskRange {
        std::size_t Begin;
        std::size_t End;
    };
} // namespace

std::string Logger::Redact(const std::string_view Text) {
    // Linear-time scanner. The previous std::regex version could throw error_complexity
    // (and burn CPU for seconds) on long upper-case runs, terminating the process.
    // Found in the M0 security pass, see docs/SECURITY.md.
    std::vector<MaskRange> Masks;

    // 1) Cookie pairs: NAME = value, value ending at ';', whitespace, '"' or end.
    //    Each '=' walks back over one identifier; identifiers between '=' signs don't
    //    overlap, so the total work is linear.
    for (std::size_t Equals = Text.find('='); Equals != std::string_view::npos; Equals = Text.find('=', Equals + 1)) {
        std::size_t NameEnd = Equals;
        while (NameEnd > 0 && IsSpace(Text[NameEnd - 1])) {
            --NameEnd;
        }
        std::size_t NameBegin = NameEnd;
        while (NameBegin > 0 && IsCookieNameChar(Text[NameBegin - 1])) {
            --NameBegin;
        }
        if (NameBegin == NameEnd || !IsSecretCookieName(Text.substr(NameBegin, NameEnd - NameBegin))) {
            continue;
        }
        std::size_t ValueBegin = Equals + 1;
        while (ValueBegin < Text.size() && IsSpace(Text[ValueBegin])) {
            ++ValueBegin;
        }
        std::size_t ValueEnd = ValueBegin;
        while (ValueEnd < Text.size() && Text[ValueEnd] != ';' && Text[ValueEnd] != '"' && !IsSpace(Text[ValueEnd]) &&
               Text[ValueEnd] != '\r' && Text[ValueEnd] != '\n') {
            ++ValueEnd;
        }
        if (ValueEnd > ValueBegin) {
            Masks.push_back({ValueBegin, ValueEnd});
        }
    }

    // 2) Authorization header values: everything after "Authorization:" / "authorization=" to end of line or quote.
    for (std::size_t Found = FindInsensitive(Text, "authorization", 0); Found != std::string_view::npos;
         Found = FindInsensitive(Text, "authorization", Found + 1)) {
        std::size_t Cursor = Found + std::string_view("authorization").size();
        if (Cursor < Text.size() && Text[Cursor] == '"') {
            ++Cursor; // JSON-style key: "Authorization": "..."
        }
        while (Cursor < Text.size() && IsSpace(Text[Cursor])) {
            ++Cursor;
        }
        if (Cursor >= Text.size() || (Text[Cursor] != ':' && Text[Cursor] != '=')) {
            continue;
        }
        ++Cursor;
        while (Cursor < Text.size() && (IsSpace(Text[Cursor]) || Text[Cursor] == '"')) {
            ++Cursor;
        }
        std::size_t ValueEnd = Cursor;
        while (ValueEnd < Text.size() && Text[ValueEnd] != '"' && Text[ValueEnd] != '\r' && Text[ValueEnd] != '\n') {
            ++ValueEnd;
        }
        if (ValueEnd > Cursor) {
            Masks.push_back({Cursor, ValueEnd});
        }
    }

    // 3) JSON string fields that carry tokens. The value runs to the first UNESCAPED quote,
    //    so a value containing \" can no longer leak its tail.
    static constexpr std::array<std::string_view, 10> TokenKeys = {
        "\"access_token\"", "\"refresh_token\"", "\"id_token\"", "\"poToken\"", "\"po_token\"",
        "\"visitorData\"", "\"token\"", "\"SAPISID\"", "\"cookie\"", "\"Cookie\""};
    for (const std::string_view Key : TokenKeys) {
        for (std::size_t Found = Text.find(Key); Found != std::string_view::npos; Found = Text.find(Key, Found + 1)) {
            std::size_t Cursor = Found + Key.size();
            while (Cursor < Text.size() && IsSpace(Text[Cursor])) {
                ++Cursor;
            }
            if (Cursor >= Text.size() || Text[Cursor] != ':') {
                continue;
            }
            ++Cursor;
            while (Cursor < Text.size() && IsSpace(Text[Cursor])) {
                ++Cursor;
            }
            if (Cursor >= Text.size() || Text[Cursor] != '"') {
                continue;
            }
            const std::size_t ValueBegin = ++Cursor;
            while (Cursor < Text.size() && Text[Cursor] != '"') {
                Cursor += (Text[Cursor] == '\\') ? 2 : 1;
            }
            Masks.push_back({ValueBegin, std::min(Cursor, Text.size())});
        }
    }

    // 4) Assistant provider keys (plan 13.7, AI_AND_MCP §3): "sk-..." / "sk-ant-..." tokens
    //    anywhere (the whole token, not a prefix: CVE-2024-9606 masked only five characters),
    //    "Bearer <token>" anywhere, and the value of an "x-api-key" / "api-key" header or field.
    const auto IsKeyChar = [](const char C) {
        return (C >= 'A' && C <= 'Z') || (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9') || C == '-' || C == '_' || C == '.' || C == '~' ||
               C == '+' || C == '/' || C == '=';
    };
    for (std::size_t Found = Text.find("sk-"); Found != std::string_view::npos; Found = Text.find("sk-", Found + 1)) {
        if (Found > 0 && IsKeyChar(Text[Found - 1]) && Text[Found - 1] != '=' && Text[Found - 1] != '/') {
            continue; // inside a longer word ("task-", "disk-")
        }
        std::size_t End = Found + 3;
        while (End < Text.size() && IsKeyChar(Text[End])) {
            ++End;
        }
        if (End - Found >= 12) { // real keys are long; "sk-" in prose isn't one
            Masks.push_back({Found, End});
        }
        Found = End - 1; // resume after the token: keeps the scan linear on "sk-sk-sk-..."
    }
    for (std::size_t Found = FindInsensitive(Text, "bearer", 0); Found != std::string_view::npos; Found = FindInsensitive(Text, "bearer", Found + 1)) {
        std::size_t Cursor = Found + 6;
        if (Cursor >= Text.size() || !IsSpace(Text[Cursor])) {
            continue;
        }
        while (Cursor < Text.size() && IsSpace(Text[Cursor])) {
            ++Cursor;
        }
        std::size_t End = Cursor;
        while (End < Text.size() && IsKeyChar(Text[End])) {
            ++End;
        }
        if (End > Cursor) {
            Masks.push_back({Cursor, End});
        }
        Found = End - 1;
    }
    for (const std::string_view Name : {std::string_view("x-api-key"), std::string_view("api-key"), std::string_view("api_key")}) {
        for (std::size_t Found = FindInsensitive(Text, Name, 0); Found != std::string_view::npos; Found = FindInsensitive(Text, Name, Found + 1)) {
            std::size_t Cursor = Found + Name.size();
            if (Cursor < Text.size() && Text[Cursor] == '"') {
                ++Cursor;
            }
            while (Cursor < Text.size() && IsSpace(Text[Cursor])) {
                ++Cursor;
            }
            if (Cursor >= Text.size() || (Text[Cursor] != ':' && Text[Cursor] != '=')) {
                continue;
            }
            ++Cursor;
            while (Cursor < Text.size() && (IsSpace(Text[Cursor]) || Text[Cursor] == '"')) {
                ++Cursor;
            }
            std::size_t End = Cursor;
            while (End < Text.size() && Text[End] != '"' && Text[End] != '\r' && Text[End] != '\n' && Text[End] != ';' && Text[End] != ',' &&
                   !IsSpace(Text[End])) {
                ++End;
            }
            if (End > Cursor) {
                Masks.push_back({Cursor, End});
            }
        }
    }

    if (Masks.empty()) {
        return std::string(Text);
    }

    std::ranges::sort(Masks, [](const MaskRange& A, const MaskRange& B) { return A.Begin < B.Begin; });
    std::string Result;
    Result.reserve(Text.size());
    std::size_t Written = 0;
    for (const MaskRange& Mask : Masks) {
        if (Mask.End <= Written) {
            continue; // fully inside an earlier (overlapping) mask
        }
        const std::size_t Begin = std::max(Mask.Begin, Written);
        Result.append(Text.substr(Written, Begin - Written));
        if (Begin == Mask.Begin) {
            Result.append("<redacted>");
        }
        Written = Mask.End;
    }
    Result.append(Text.substr(std::min(Written, Text.size())));
    return Result;
}

std::string Logger::Sanitise(std::string_view Message) {
    std::string Truncated;
    if (Message.size() > MaxMessageBytes) {
        Truncated = std::format("{}...[truncated {} bytes]", Message.substr(0, MaxMessageBytes), Message.size() - MaxMessageBytes);
        Message = Truncated;
    }

    const std::string Redacted = Redact(Message);

    // Escape control characters so a logged title or response can't forge extra log lines
    // (CR/LF) or drive the console with ANSI escape sequences.
    std::string Result;
    Result.reserve(Redacted.size());
    for (const char Character : Redacted) {
        const auto Byte = static_cast<unsigned char>(Character);
        if (Character == '\n') {
            Result += "\\n";
        } else if (Character == '\r') {
            Result += "\\r";
        } else if (Character == '\t') {
            Result += '\t';
        } else if (Byte < 0x20 || Byte == 0x7F) {
            Result += std::format("\\x{:02x}", Byte);
        } else {
            Result += Character;
        }
    }
    return Result;
}

void Logger::Log(const LogCategory& Category, const LogLevel Level, const std::string_view Message) noexcept {
    // Fail closed: logging must never take the process down. Any failure while building or
    // writing the line (allocation, filesystem) drops the message instead of propagating.
    try {
        WriteLine(Category, Level, Message);
    } catch (...) {
#ifdef _WIN32
        OutputDebugStringA("[ytm] Logger: dropped a message after an internal error\n");
#endif
    }
}

void Logger::WriteLine(const LogCategory& Category, const LogLevel Level, const std::string_view Message) {
    // ISO-8601 UTC with millisecond precision — replaces the old ctime() output, which
    // embedded a trailing newline inside the brackets.
    const auto Now = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
    const std::string Line = std::format("[{:%FT%T}Z][{}][{}] {}\n", Now, LogLevelToString(Level), Category.Name, Sanitise(Message));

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

    if (LogFile) {
        LogBuffer += Line;
        CurrentFileBytes += Line.size();
        if (Level >= LogLevel::Warning || LogBuffer.size() >= 64 * 1024) {
            // Warnings and errors are what we read after a crash, so don't leave them in the buffer.
            FlushBuffer();
        }
        if (CurrentFileBytes >= MaxBytesPerFile) {
            RotateFiles();
            OpenLiveFile();
        }
    }
}

void Logger::Flush() {
    std::scoped_lock Lock(Mutex);
    FlushBuffer();
}

} // namespace unsignedhx
