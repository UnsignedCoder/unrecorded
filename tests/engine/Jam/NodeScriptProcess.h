#pragma once
#include <filesystem>
#include <string>

namespace unsignedhx::Testing {
    /**
     * @brief Runs one dependency-free Node script (a local test server) and hands back the first
     *        line it prints, then kills it on destruction.
     *
     * Like JamServerProcess, node runs in a kill-on-close job object, so it dies with the test
     * process even after a crash or a ctest timeout; it also gets a stdin pipe that this object
     * closes on Stop, which the scripts treat as "exit".
     */
    class NodeScriptProcess {
    public:
        NodeScriptProcess() = default;
        ~NodeScriptProcess();
        NodeScriptProcess(const NodeScriptProcess&) = delete;
        NodeScriptProcess& operator=(const NodeScriptProcess&) = delete;

        /** @brief Whether node is on PATH. */
        static bool IsAvailable(std::string& OutWhy);
        /**
         * @brief Starts `node <Script>` and waits up to 15 s for its first stdout line.
         * @param Script The .mjs file.
         * @param OutFirstLine The line (without the newline).
         * @param OutWhy Why it couldn't start.
         */
        bool Start(const std::filesystem::path& Script, std::string& OutFirstLine, std::string& OutWhy);
        /** @brief Kills it (and its job). */
        void Stop();

    private:
        /** Kill-on-close job object holding node (HANDLE). */
        void* Job = nullptr;
        /** Process handle (HANDLE). */
        void* Process = nullptr;
        /** Write end of its stdin (HANDLE); closing it asks the script to exit. */
        void* StdinWrite = nullptr;
    };
} // namespace unsignedhx::Testing
