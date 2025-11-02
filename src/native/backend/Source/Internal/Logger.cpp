//
// Created by HX on 11/2/2025.
//

#include "Logger.h"
#include <chrono>
#include <iostream>
#include <windows.h>

using string = std::string;


std::shared_ptr<unsignedhx::Logger> unsignedhx::Logger::GetLogger() {
    
    if (!m_logger) {
        const time_t currentTime = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        const string currentTimeStr = std::ctime(&currentTime);
        m_logFileName = "ytm " + currentTimeStr + ".log";
        m_logFile = std::ofstream(m_logFileName, std::ios::app);

        return m_logger = std::make_shared<Logger>();
    } 
    return m_logger;
}

void unsignedhx::Logger::log(const std::string& logCategory, const LogLevel logLevel, const std::string& message) {
    string localLevel;
    HANDLE consoleHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    switch (logLevel) {
    case LogLevel::INFO:
        localLevel = "INFO";
        SetConsoleTextAttribute(consoleHandle, 10);
        break;
    case LogLevel::WARNING:
        localLevel = "WARNING";
        SetConsoleTextAttribute(consoleHandle, 6);
        break;
    case LogLevel::ERR:
        localLevel = "ERROR";
        SetConsoleTextAttribute(consoleHandle, 12);
        break;
    default: ;
    }
    const time_t currentTime = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    std::cout << "[" << std::ctime(&currentTime) << "][" << localLevel << "][" << logCategory << "] " << message << "\n";
    SetConsoleTextAttribute(consoleHandle, 7);
    m_logFile.open(m_logFileName, std::ios::app);
    if (m_logFile.is_open()) {
        m_logFile << "[" << std::ctime(&currentTime) << "][" << localLevel << "][" << logCategory << "] " << message << "\n";
        m_logFile.close();
    }
}
