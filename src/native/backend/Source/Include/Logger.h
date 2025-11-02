//
// Created by HX on 11/2/2025.
//

#pragma once
#include <fstream>
#include <memory>
#include <vector>

using string = std::string;

enum class LogLevel{
    INFO, WARNING, ERR
};

namespace unsignedhx {
    
class Logger {
public:
    Logger(const Logger&) = delete;

    Logger() = default;
    
    static std::shared_ptr<Logger> GetLogger();

    static void log(const std::string& logCategory, LogLevel logLevel, const std::string& message);

private:
    static std::ofstream m_logFile;

    static string m_logFileName;

    static std::shared_ptr<Logger> m_logger;
};
}

