#pragma once
#include <cstdint>
#include <map>
#include <string>

namespace unsignedhx::Testing {
    /**
     * @brief Runs the real Jam server (`node src/main.ts` in server/jam) on an ephemeral port for
     *        integration tests, and kills it on destruction.
     *
     * Node runs in a kill-on-close job object, so it dies with the test process even when that
     * process crashes or is killed by a ctest timeout.
     *
     * Start() returns false (and the test skips) when node or `server/jam/node_modules/ws` is
     * missing, so machines without Node still run the rest of the suite.
     */
    class JamServerProcess {
    public:
        JamServerProcess() = default;
        ~JamServerProcess();
        JamServerProcess(const JamServerProcess&) = delete;
        JamServerProcess& operator=(const JamServerProcess&) = delete;

        /**
         * @brief Whether the server can run here at all: `server/jam/node_modules/ws` exists and
         *        node is on PATH. Fixtures call it from SetUp, where a GTEST_SKIP really skips
         *        (one inside a helper only returns from the helper; the test body runs on).
         */
        static bool IsAvailable(std::string& OutWhy);
        /**
         * @brief Starts the server and waits (up to 15 s) for its `server.listening` line.
         * @param Env Extra JAM_* variables (e.g. JAM_FAILOVER_GRACE_MS).
         * @param OutWhy Why it couldn't start.
         */
        bool Start(const std::map<std::string, std::string>& Env, std::string& OutWhy);
        /** @brief "ws://127.0.0.1:<port>". */
        std::string Url() const;
        /** @brief Freezes every thread of the server (the network "drops" for everyone). */
        void Suspend();
        /** @brief Undoes Suspend. */
        void Resume();
        /** @brief Kills it (and its job). Url, Suspend and Resume do nothing useful afterwards. */
        void Stop();

    private:
        /** Kill-on-close job object holding node (HANDLE). */
        void* Job = nullptr;
        /** Process handle (HANDLE). */
        void* Process = nullptr;
        /** Process id; 0 when not running. */
        std::uint32_t Pid = 0;
        /** Read end of its stdout (HANDLE). */
        void* StdoutRead = nullptr;
        /** The port it listens on. */
        int Port = 0;
    };
} // namespace unsignedhx::Testing
