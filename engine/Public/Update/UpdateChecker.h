#pragma once

#include <chrono>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {

    /**
     * @brief A semantic version (semver 2.0.0): MAJOR.MINOR.PATCH[-prerelease][+build].
     *
     * Build metadata is parsed and ignored for ordering, as semver says. Pre-release
     * identifiers order numerically when both are numbers, else by ASCII; a version with a
     * pre-release sorts before the same version without one.
     */
    struct SemVer {
        /** Major number. */
        std::uint32_t Major = 0;
        /** Minor number. */
        std::uint32_t Minor = 0;
        /** Patch number. */
        std::uint32_t Patch = 0;
        /** Dot-separated pre-release identifiers ("rc.1"), empty for a release. */
        std::string PreRelease;

        /**
         * @brief Parses "1.2.3", "v1.2.3", "1.2.3-rc.1+abc". Strict: no leading zeros, no spaces,
         *        identifiers from [0-9A-Za-z-], at most 64 characters, numbers below 2^31.
         * @return std::nullopt for anything else.
         */
        static std::optional<SemVer> Parse(std::string_view Text);

        /** @brief Semver precedence (build metadata ignored). */
        std::strong_ordering operator<=>(const SemVer& Other) const;
        /** @brief Equal precedence. */
        bool operator==(const SemVer& Other) const { return (*this <=> Other) == std::strong_ordering::equal; }

        /** @brief "1.2.3" or "1.2.3-rc.1". */
        std::string ToString() const;
    };

    /** @brief A newer release found on GitHub, already validated. */
    struct UpdateInfo {
        /** The release version ("1.2.0"). */
        std::string Version;
        /** The tag it came from ("v1.2.0"). */
        std::string Tag;
        /**
         * The release page to open in the browser, built by us from the validated tag
         * (`https://github.com/UnsignedCoder/unrecorded/releases/tag/<tag>`); the response's own
         * URLs are never used.
         */
        std::string PageUrl;
    };

    /** @brief What a check found. */
    struct UpdateCheckResult {
        /** Set when a newer release exists. */
        std::optional<UpdateInfo> Update;
        /** True when a scheduled check was skipped because the last one was under 24 h ago. */
        bool bSkippedRecentlyChecked = false;
    };

    /**
     * @brief Asks GitHub Releases whether a newer Unrecorded exists. It only ever reports:
     *        nothing is downloaded or run (9.10.3, ADR-0081).
     *
     * One GET to the pinned URL `https://api.github.com/repos/UnsignedCoder/unrecorded/releases/latest`:
     * HTTPS only (HttpClient refuses http), no redirects followed (a 3xx is an error), 10 s
     * timeout, 256 KB response cap, JSON depth 16. From the answer only `tag_name`, `draft` and
     * `prerelease` are read; the tag must be a strict semver with a "v" prefix, and the page URL
     * is rebuilt from it, so a tampered response can at worst announce a version that doesn't
     * exist (the page then 404s on github.com). Scheduled checks run at most once a day; the
     * time of the last check is kept in a small file (not in settings.json).
     *
     * @note Thread-safe for one caller at a time (the engine runs it on its TaskPool).
     * @see docs/PLATFORM_WINDOWS.md "Update check", docs/SECURITY.md "M9 (part 2)"
     */
    class UpdateChecker {
    public:
        /** The transport (HttpClient::Send in the engine, a fake in tests). */
        using SendFn = std::function<Result<HttpResponse>(const HttpRequest& Request, const std::stop_token& Token)>;

        /** The only URL the checker contacts. */
        static constexpr const char* LatestReleaseUrl = "https://api.github.com/repos/UnsignedCoder/unrecorded/releases/latest";
        /** Release pages live under this prefix (the app's ExternalUrlGuard allows it). */
        static constexpr const char* ReleasePagePrefix = "https://github.com/UnsignedCoder/unrecorded/releases/tag/";
        /** Response size cap: a real answer is a few KB. */
        static constexpr std::size_t MaxResponseBytes = 256 * 1024;
        /** Minimum time between scheduled checks. */
        static constexpr std::chrono::hours CheckInterval{24};

        /**
         * @param InSend The transport.
         * @param InStateFile Where the last check time is kept (`<Data>/update_check.json`); empty: in memory only.
         * @param InCurrentVersion This build's version (EngineVersion).
         */
        UpdateChecker(SendFn InSend, std::filesystem::path InStateFile, std::string InCurrentVersion);

        /**
         * @brief Checks GitHub (blocking; run it on a worker).
         * @param bForce True for "Check now": ignores the daily limit.
         * @param Now The current time (a parameter so tests control it).
         * @param Token Cancels the request.
         * @return The result, or the transport/parse error (no release yet, HTTP 404, is "no update").
         */
        Result<UpdateCheckResult> Check(bool bForce, std::chrono::system_clock::time_point Now, const std::stop_token& Token = {});

        /**
         * @brief Validates a `/releases/latest` body and returns the release it names.
         * @return InvalidResponse for a draft, a pre-release, a missing or malformed tag, or bad JSON.
         */
        static Result<UpdateInfo> ParseLatestRelease(std::string_view Json);

        /** @brief True when Candidate is newer than Current (both semver); false if either fails to parse. */
        static bool IsNewer(std::string_view Candidate, std::string_view Current);

    private:
        /** Reads the last check time from StateFile (nullopt when missing or unreadable). */
        std::optional<std::chrono::system_clock::time_point> ReadLastCheck() const;
        /** Writes the last check time to StateFile (best effort, atomic). */
        void WriteLastCheck(std::chrono::system_clock::time_point When);

        /** The transport. */
        SendFn Send;
        /** `<Data>/update_check.json`, or empty. */
        std::filesystem::path StateFile;
        /** This build's version. */
        std::string CurrentVersion;
        /** Last check time when there is no state file. */
        std::optional<std::chrono::system_clock::time_point> LastCheckInMemory;
    };

} // namespace unsignedhx
