//
// Created by HX on 11/2/2025.
//

#pragma once
#include <fstream>
#include <memory>

using string = std::string;

/**
 * @brief Defines the severity levels for log messages
 * 
 * Categorizes log messages by importance to allow filtering and different handling
 * of messages based on their criticality.
 */
enum class LogLevel {
    INFO,    ///< General information messages for normal operation tracking
    WARNING, ///< Indicates potential issues that don't prevent operation
    ERR      ///< Error conditions that may affect functionality
};

namespace unsignedhx {
    /**
     * @brief Singleton logger class for application-wide logging
     * 
     * Provides centralized logging functionality with both console output (colored by severity)
     * and file persistence. Implements singleton pattern to ensure consistent logging
     * configuration across the entire application.
     * 
     * @Note Console logging uses Windows-specific API for colored output
     * @See LogLevel for available severity levels
     */
    class Logger {
        public:
            /**
             * @brief Retrieves the singleton logger instance
             * 
             * Creates the instance on first call and returns the same instance on subsequent calls.
             * 
             * @return Logger& Reference to the singleton logger instance
             */
            static Logger& GetLogger ();

            /**
             * @brief Records a log message with specified category and severity
             * 
             * Formats the message with timestamp, category, and severity level, then outputs
             * to both console (with color coding) and log file. Thread-safe for concurrent
             * logging from multiple threads.
             * 
             * @param logCategory Functional area or module generating the message (e.g., "Network", "Database")
             * @param logLevel Severity level of the message
             * @param message The actual content to be logged
             * 
             * @Example 
             * @code
             * Logger::GetLogger().log("Network", LogLevel::INFO, "Connection established");
             * @endcode
             */
            void log ( const std::string& logCategory, LogLevel logLevel, const std::string& message );

            // Delete copy constructor to prevent duplicate instances
            Logger ( const Logger& ) = delete;

        private:
            Logger () = default; ///< Private constructor to enforce singleton pattern

            std::ofstream m_logFile; ///< File stream for persistent log storage

            // Internal helper functions (implementation not shown)
            // std::string getCurrentTimestamp();  // Gets formatted timestamp
            // void setConsoleColor(LogLevel level); // Sets console text color
            // void resetConsoleColor(); // Resets console to default color
    };
} // namespace unsignedhx
