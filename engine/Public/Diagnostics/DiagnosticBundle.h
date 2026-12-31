#pragma once
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Diagnostics/BundleRedactor.h"

namespace unsignedhx {

    /**
     * @brief Collects what a bug report needs into one zip, redacted on the way out (plan 9.9).
     *
     * ```
     * unrecorded-diagnostics-20261126-203000.zip
     *   README.txt        what this is, what was removed, that nothing was uploaded
     *   about.txt         versions (app, engine, Qt, Windows) and the settings summary
     *   logs/ytm.log      the last MaxLogBytes of each log, starting at a line boundary
     *   logs/ytm.1.log ...
     *   crashes/crash-*.txt   the newest MaxCrashReports crash reports
     * ```
     *
     * Every file goes through BundleRedactor (the Logger's filter again, plus cookies, tokens,
     * e-mails, the account's name and handle, and profile paths). Not included, by design:
     * settings.json itself (the caller passes a summary), cookies.bin, caches, the library and
     * history databases, and any dump of memory.
     *
     * @note Blocking file I/O: call it from a worker thread (the app uses QThreadPool).
     * @see docs/PLATFORM_WINDOWS.md (Diagnostic bundle), ADR-0055
     */
    class DiagnosticBundle {
    public:
        /** @brief Everything the bundle is made from. */
        struct Request {
            /** Folder with ytm.log, ytm.N.log and crash-*.txt. */
            std::filesystem::path LogsDir;
            /**
             * A second folder of crash-*.txt reports, or empty. Android keeps them in
             * `files/crash/` (the Java crash writer and the exit-info reader, ADR-0322); they
             * are merged with LogsDir's, newest first.
             */
            std::filesystem::path CrashDir;
            /** Folder the user picked; the zip is written inside it. */
            std::filesystem::path OutputFolder;
            /** Ordered "label: value" lines for about.txt (versions, build). */
            std::vector<std::pair<std::string, std::string>> About;
            /** The settings summary (one "key = value" per line), already free of secrets; redacted again anyway. */
            std::string SettingsSummary;
            /** Account identifiers and the profile folder for the redactor. */
            BundleRedactor::Context Redaction;
            /** Timestamp for the file name and the entries (local time is applied inside). */
            std::chrono::system_clock::time_point Now = std::chrono::system_clock::now();
        };

        /** Most bytes taken from the end of each log file. */
        static constexpr std::size_t MaxLogBytes = 2 * 1024 * 1024;
        /** Most crash reports included (newest first). */
        static constexpr std::size_t MaxCrashReports = 10;

        /**
         * @brief Builds the bundle and writes it atomically into Request.OutputFolder.
         * @return The zip's full path; InvalidArgument if the output folder doesn't exist,
         *         IoError if writing failed.
         */
        static Result<std::filesystem::path> Write(const Request& In);

        /** @brief "Windows 10.0.26100" (from RtlGetVersion, which doesn't lie about the version), or the OS name elsewhere. */
        static std::string OperatingSystem();

        /**
         * @brief The tail of a log: at most MaxBytes from the end, cut forward to the next line
         *        start so no line (and no secret in it) is split. Public for tests.
         */
        static std::string Tail(std::string_view Text, std::size_t MaxBytes);
    };

} // namespace unsignedhx
