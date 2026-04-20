//
// Created by HX on 11/2/2025.
//

#include "Logger.h"
#include <chrono>
#include <iostream>
#include <windows.h>

using string = std::string;;

/**
 * @brief Retrieves the singleton logger instance
 * 
 * Creates and returns the static logger instance on first call, ensuring only one 
 * logger exists throughout the application. Uses function-static variable for 
 * automatic cleanup and thread-safe initialization (C++11 guarantee).
 * 
 * @return unsignedhx::Logger& Reference to the singleton logger instance
 * 
 * @Note Thread-safe in C++11 and later due to static local variable initialization
 */
unsignedhx::Logger& unsignedhx::Logger::GetLogger () {
    static Logger logger;
    return logger;
}

/**
 * @brief Records a log message with category and severity level
 * 
 * Formats and outputs log messages to both console (with color coding) and file.
 * Console displays colored messages for quick visual severity identification,
 * while file provides persistent storage of all log entries with timestamps.
 * 
 * @param logCategory Functional module or area generating the message
 * @param logLevel Importance level determining color and filtering
 * @param message Actual content to be recorded in the log
 * 
 * @Note Console colors: Green=INFO, Yellow=WARNING, Red=ERROR, Gray=Default
 * @Remark File is opened/closed per message to ensure data persistence
 * @Warning High-frequency logging may impact performance due to file I/O overhead
 * @See LogLevel for available severity level definitions
 */
void unsignedhx::Logger::log ( const std::string& logCategory, const LogLevel logLevel, const std::string& message ) {
    string localLevel;
    HANDLE consoleHandle = GetStdHandle(STD_OUTPUT_HANDLE);

    // Map log level to console color and string representation
    // Color codes: 10=Green, 6=Yellow, 12=Red, 7=LightGray (default)
    switch (logLevel) {
        case LogLevel::INFO: localLevel = "INFO";
            SetConsoleTextAttribute(consoleHandle, 10); // Green
            break;
        case LogLevel::WARNING: localLevel = "WARNING";
            SetConsoleTextAttribute(consoleHandle, 6); // Yellow
            break;
        case LogLevel::ERR: localLevel = "ERROR";
            SetConsoleTextAttribute(consoleHandle, 12); // Red
            break;
        default: ;
    }

    // Capture current system time for timestamping
    const time_t currentTime = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    // Output formatted message to console with timestamp and metadata
    std::cout << "[" << std::ctime(&currentTime) << "][" << localLevel << "][" << logCategory << "] " << message <<
            "\n";

    // Restore default console color to prevent affecting subsequent output
    SetConsoleTextAttribute(consoleHandle, 7);

    // Write identical log entry to file for permanent record
    // File opened in append mode to preserve existing log data
    m_logFile.open("ytma.log", std::ios::app);
    if (m_logFile.is_open()) {
        m_logFile << "[" << std::ctime(&currentTime) << "][" << localLevel << "][" << logCategory << "] " << message <<
                "\n";
        m_logFile.close();
    }
}
