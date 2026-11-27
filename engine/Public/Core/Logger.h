//
// Created by HX on 11/2/2025.
//

#pragma once
#include <optional>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/SafeFs.h"

namespace unsignedhx {
    /**
     * @brief Severity levels for log messages, ordered from least to most severe.
     *
     * A category only emits messages at or above its MinimumLevel, so the ordering
     * here is load-bearing — don't reorder the enumerators.
     *
     * @see LogCategory
     */
    enum class LogLevel : std::uint8_t {
        Trace    = 0, ///< Fine-grained diagnostic output (per-chunk, per-frame)
        Debug    = 1, ///< Developer-facing debugging info
        Info     = 2, ///< Normal operational messages
        Warning  = 3, ///< Recoverable anomalies
        Error    = 4, ///< Operation failed; application continues
        Critical = 5, ///< Unrecoverable failure; application may exit
    };

    /**
     * @brief Returns the fixed-width display name of a log level ("INFO", "WARN", ...).
     * @param Level The level to name.
     */
    std::string_view LogLevelToString(LogLevel Level);

    /**
     * @brief A named logging channel, modelled on Unreal's DECLARE_LOG_CATEGORY.
     *
     * Each engine subsystem owns one category (LogAudio, LogStream, ...) so its
     * verbosity can be tuned or silenced independently at runtime. Categories register
     * themselves with the Logger on construction, which lets Settings address them by
     * name ("LogStream" -> Debug).
     *
     * @note Instances are expected to have static storage duration (see the
     *       YTM_DEFINE_LOG_CATEGORY macro) — the Logger keeps raw pointers to them.
     * @see Logger, YTM_LOG
     */
    struct LogCategory {
        /**
         * @brief Creates and self-registers a category.
         * @param InName Category name as shown in log lines.
         * @param InMinimumLevel Messages below this level are dropped.
         */
        LogCategory(const char* InName, LogLevel InMinimumLevel);

        LogCategory(const LogCategory&) = delete;
        LogCategory& operator=(const LogCategory&) = delete;

        /** @brief True if a message at Level would currently be written. Cheap enough to call per message. */
        bool ShouldLog(LogLevel Level) const {
            return bEnabled.load(std::memory_order_relaxed)
                && static_cast<std::uint8_t>(Level) >= static_cast<std::uint8_t>(MinimumLevel.load(std::memory_order_relaxed));
        }

        /** Category name as printed in log lines. */
        const char* Name;
        /** Lowest level this category emits; tunable at runtime. */
        std::atomic<LogLevel> MinimumLevel;
        /** Master switch for the category. */
        std::atomic<bool> bEnabled{true};
    };

    /**
     * @brief Thread-safe singleton logger for the whole engine.
     *
     * Formats every message as `[ISO-8601 UTC][LEVEL][Category] message`, writes it to
     * the console (colour-coded by severity, as the original logger did) and to a
     * persistent, size-rotated log file. Every message passes through a redaction
     * filter first so cookies, SAPISID hashes and tokens can never reach disk.
     *
     * @note Prefer the YTM_LOG macro over calling Log() directly — the macro skips the
     *       std::format cost entirely when the category would drop the message.
     * @warning The file stream stays open for the process lifetime; call Shutdown() (or
     *          rely on static destruction) to flush on exit.
     * @see LogCategory, LogCategories.h
     */
    class Logger {
    public:
        /**
         * @brief Retrieves the singleton logger instance.
         *
         * Created on first call; function-local static initialisation is thread-safe
         * since C++11.
         *
         * @return Logger& Reference to the singleton logger instance
         */
        static Logger& GetLogger();

        Logger(const Logger&) = delete;
        Logger& operator=(const Logger&) = delete;

        ~Logger();

        // --- Output configuration ---

        /**
         * @brief Starts writing to `<LogDirectory>/ytm.log`, rotating any previous session's file.
         *
         * The previous session's log becomes ytm.1.log (and so on up to MaxFiles), so a
         * crash log is never overwritten by the next launch. During a session, the file
         * rotates again whenever it grows past MaxBytesPerFile.
         *
         * @param LogDirectory Folder to write into; created if missing.
         * @param MaxBytesPerFile Size threshold that triggers mid-session rotation.
         * @param MaxFiles How many rotated files (ytm.1.log .. ytm.N.log) to keep.
         * @return False if the directory or file couldn't be opened (console logging continues).
         */
        bool EnableFileOutput(const std::filesystem::path& LogDirectory, std::uintmax_t MaxBytesPerFile = 8ull * 1024 * 1024, int MaxFiles = 5);

        /** @brief Turns console (stdout + debugger output) mirroring on or off. */
        void SetConsoleOutput(bool bEnabled);

        // --- Category control ---

        /**
         * @brief Changes a category's minimum level by name, e.g. from Settings.
         * @param CategoryName Name passed to YTM_DEFINE_LOG_CATEGORY (e.g. "LogStream").
         * @param Level New minimum level.
         * @return False if no category with that name is registered.
         */
        bool SetCategoryLevel(std::string_view CategoryName, LogLevel Level);

        /**
         * @brief Enables or silences a category by name.
         * @return False if no category with that name is registered.
         */
        bool SetCategoryEnabled(std::string_view CategoryName, bool bEnabled);

        /**
         * @brief A category's current minimum level, for the settings UI.
         * @return nullopt if no category with that name is registered.
         */
        std::optional<LogLevel> GetCategoryLevel(std::string_view CategoryName) const;

        /** @brief Names of every registered category, for the settings UI. */
        std::vector<std::string> GetCategoryNames() const;

        // --- Logging ---

        /**
         * @brief Records a log message with the given category and severity.
         *
         * Redacts secrets, formats the line, then writes it to every enabled output.
         * Thread-safe for concurrent logging from multiple threads.
         *
         * @param Category Functional area generating the message.
         * @param Level Severity level of the message.
         * @param Message The actual content to be logged.
         * @note Does NOT re-check Category.ShouldLog — the YTM_LOG macro already did.
         * @note noexcept and fail-closed: an internal failure drops the message rather than
         *       terminating the process (logging is called from worker threads everywhere).
         */
        void Log(const LogCategory& Category, LogLevel Level, std::string_view Message) noexcept;

        /** @brief Flushes the file stream. Called automatically for Error and above. */
        void Flush();

        /**
         * @brief Strips credentials from a string before it is logged.
         *
         * Masks cookie values (SAPISID, SID, __Secure-*, LOGIN_INFO, ...),
         * `Authorization:` header values, and JSON fields that look like tokens
         * (access_token, refresh_token, poToken, visitorData). Public so other sinks
         * (diagnostic bundles, crash reports) can reuse the exact same rules.
         *
         * @param Text Raw message.
         * @return The message with secret values replaced by "<redacted>".
         */
        static std::string Redact(std::string_view Text);

        /**
         * @brief Everything done to a message before it's written: cap at MaxMessageBytes,
         *        Redact(), then escape control characters (CR/LF become \r \n, other C0
         *        controls and DEL become \xNN) so logged data can't forge log lines or drive
         *        the console with ANSI sequences.
         * @note Linear time in the message length; safe on multi-megabyte inputs.
         */
        static std::string Sanitise(std::string_view Message);

        /** Longest message body written; longer messages are truncated with a marker. */
        static constexpr std::size_t MaxMessageBytes = 16 * 1024;

    private:
        /** The throwing part of Log(), wrapped by its fail-closed try/catch. */
        void WriteLine(const LogCategory& Category, LogLevel Level, std::string_view Message);

        friend struct LogCategory;

        Logger() = default;

        /** Adds a category to the registry; called from LogCategory's constructor. */
        void RegisterCategory(LogCategory& Category);

        /** Shifts ytm.N.log files up by one and moves the live file to ytm.1.log (link-safe renames). Caller holds Mutex. */
        void RotateFiles();

        /** Creates a fresh ytm.log through SafeFs (never follows a planted link). Caller holds Mutex. */
        bool OpenLiveFile();

        /** Writes LogBuffer to LogFile. Caller holds Mutex. */
        void FlushBuffer();

        /** Flushes and closes LogFile. Caller holds Mutex. */
        void CloseLiveFile();

        /** Guards the file stream, the counters and the category registry. */
        mutable std::mutex Mutex;
        /** Every category constructed so far (static storage, never freed). */
        std::vector<LogCategory*> Categories;
        /** The live ytm.log, created with CREATE_NEW + FILE_FLAG_OPEN_REPARSE_POINT (M0-10); stays open between messages. */
        UniqueFileHandle LogFile;
        /** Lines not yet written to LogFile (flushed at 64 KB, on warnings, Flush() and rotation). */
        std::string LogBuffer;
        /** Directory the log files live in. */
        std::filesystem::path LogDirectory;
        /** Size threshold for mid-session rotation. */
        std::uintmax_t MaxBytesPerFile = 0;
        /** Number of rotated files kept. */
        int MaxFiles = 0;
        /** Bytes written to the current file, tracked to avoid stat() per message. */
        std::uintmax_t CurrentFileBytes = 0;
        /** Whether console output is enabled. */
        std::atomic<bool> bConsoleOutput{true};
    };
} // namespace unsignedhx

/**
 * Declares a log category for use across translation units (put in a header).
 * Mirrors Unreal's DECLARE_LOG_CATEGORY_EXTERN.
 */
#define YTM_DECLARE_LOG_CATEGORY(CategoryName) extern ::unsignedhx::LogCategory CategoryName

/**
 * Defines a log category (put in exactly one .cpp).
 * @param DefaultLevel One of Trace/Debug/Info/Warning/Error/Critical.
 */
#define YTM_DEFINE_LOG_CATEGORY(CategoryName, DefaultLevel) \
    ::unsignedhx::LogCategory CategoryName{#CategoryName, ::unsignedhx::LogLevel::DefaultLevel}

/**
 * Logs through a category with std::format syntax, same calling shape as UE_LOG:
 * `YTM_LOG(LogStream, Warning, "itag {} missing for {}", Itag, VideoId);`
 * The format arguments are not evaluated when the category would drop the message.
 */
#define YTM_LOG(CategoryName, Level, Format, ...)                                                          \
    do {                                                                                                   \
        if ((CategoryName).ShouldLog(::unsignedhx::LogLevel::Level)) {                                     \
            ::unsignedhx::Logger::GetLogger().Log((CategoryName), ::unsignedhx::LogLevel::Level,           \
                                                  std::format(Format __VA_OPT__(,) __VA_ARGS__));          \
        }                                                                                                  \
    } while (0)
