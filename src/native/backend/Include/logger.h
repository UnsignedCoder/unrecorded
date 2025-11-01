#pragma once
#include <string>
#include <fstream>
#include <unordered_map>

enum class LogLevel {
    Info,
    Warning,
    Error,
    Debug
};

inline const char* to_string( const LogLevel level ) {
    switch (level) {
        case LogLevel::Info: return "Info";
        case LogLevel::Warning: return "Warning";
        case LogLevel::Error: return "Error";
        case LogLevel::Debug: return "Debug";
    }
}

class logger
{
public:
    explicit logger(const std::string& loggerName);
    void log(const std::string& message, LogLevel level);
    static void createLogger(const std::string& name);
    static logger& getLogger(const std::string& name);

private:
    std::string m_logName;
    std::ofstream m_logFile;
    static std::unordered_map<std::string, logger> m_loggerRegistry;
};
