#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <QString>

#include "app/Public/Platform/DiscordFrame.h"

namespace unsignedhx {
    /**
     * @brief Construction options for DiscordPresence. Code-level only: no setting, environment
     *        variable or command-line switch reaches them, and the app uses the defaults.
     *        Tests pass their own pipe name and, to talk to a stand-in server, a verifier.
     */
    struct DiscordPresenceOptions {
        /** Pipe name without the index 0..9. */
        std::wstring PipeBaseName = L"\\\\.\\pipe\\discord-ipc-";
        /**
         * Decides whether the server of a just-opened pipe (a HANDLE) may receive anything.
         * Empty (the default) means the M9-06 check: DiscordPresence::IdentifyServer plus
         * DiscordFrame::IsTrustedServer.
         */
        std::function<bool(void* Pipe)> VerifyServer;
    };

    /**
     * @brief Discord Rich Presence over Discord's local IPC pipe, our own client (plan 9.6, ADR-0050).
     *
     * Off unless the user turns it on **and** fills in a Discord application (client) id: there
     * is no built-in id. A worker thread owns the pipe:
     * - connects to `\\.\pipe\discord-ipc-0` … `-9` with SECURITY_IDENTIFICATION (the pipe
     *   server can't impersonate us);
     * - before sending anything, verifies the server (M9-06): same logon session, and its
     *   process image carries a valid Authenticode signature from "Discord Inc."
     *   (IdentifyServer, DiscordFrame::IsTrustedServer). Any other server is closed unwritten
     *   and the next pipe index is tried; each refused process is logged once;
     * - sends the handshake (opcode 0) and waits for READY, then SET_ACTIVITY frames (opcode 1);
     * - sends at most one activity per 4 s (Discord allows 5 per 20 s) and only the latest one;
     * - retries every 15 s while Discord isn't running; reads and discards replies (at most
     *   64 KB each) so the pipe never fills. Nothing that arrives on the pipe is acted on.
     *
     * Only the title, the artist, the timestamps and the paused state are ever sent, plus our own art asset keys when the built-in application is used (DiscordFrame::SetActivityJson).
     *
     * @note Thread-safe: Configure/SetActivity may be called from the GUI thread at any time.
     *       StatusChanged runs on the worker thread.
     */
    class DiscordPresence {
    public:
        /** Connection status for the settings page. */
        enum class Status { Off, NeedsClientId, NotRunning, Connected };

        /**
         * @param InStatusChanged Called (worker thread) when the status changes.
         * @param InOptions Pipe name and server check; the defaults are the real Discord ones.
         */
        explicit DiscordPresence(std::function<void(Status)> InStatusChanged, DiscordPresenceOptions InOptions = {});
        ~DiscordPresence();
        DiscordPresence(const DiscordPresence&) = delete;
        DiscordPresence& operator=(const DiscordPresence&) = delete;

        /**
         * @brief Turns presence on or off and sets the client id (reconnects if it changed).
         * @param bEnabled The user's setting.
         * @param ClientId Discord application id; invalid or empty keeps it off.
         */
        void Configure(bool bEnabled, const QString& ClientId);
        /** @brief What to show; nullopt clears the presence. */
        void SetActivity(const std::optional<DiscordActivity>& Activity);

        /**
         * @brief Who serves an open pipe: session, process id, image name and the image's
         *        Authenticode verdict and signer organisation.
         *
         * GetNamedPipeServerProcessId, OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION),
         * QueryFullProcessImageNameW, then WinVerifyTrust (no UI, cached revocation data only,
         * no network) and the leaf signer's O= name. Reads nothing from the pipe.
         * @param Pipe A connected client HANDLE.
         * @note Hashes the whole image file; call it on a worker thread.
         */
        static DiscordServerIdentity IdentifyServer(void* Pipe);

    private:
        /** The worker loop. */
        void Run(std::stop_token Stop);
        /** Tries every pipe; true when the handshake succeeded. Called without the lock. */
        bool Connect(const QString& ClientId);
        /** Closes the pipe (clearing the presence first if bClear). */
        void Disconnect(bool bClear);
        /** Writes one frame; false (and disconnects) on failure. */
        bool Write(DiscordFrame::Opcode Code, const QByteArray& Json);
        /** Reads one frame within TimeoutMs; nullopt on timeout or error. */
        std::optional<std::pair<DiscordFrame::Opcode, QByteArray>> Read(unsigned TimeoutMs);
        /** Reports a status change (once per change). */
        void Report(Status NewStatus);
        /** True if the server of the just-opened pipe Handle (index N) may receive anything. */
        bool AdmitServer(void* Handle, int N);

        /** Pipe name and server check. */
        DiscordPresenceOptions Options;
        /** Processes (id, start time) already refused, so they're hashed and logged once. Worker thread only. */
        std::vector<std::pair<std::uint32_t, std::uint64_t>> Refused;

        /** Status callback. */
        std::function<void(Status)> StatusChanged;
        /** Guards everything below up to the handle. */
        std::mutex Lock;
        /** Wakes the worker. */
        std::condition_variable_any Wake;
        /** The user's setting. */
        bool bEnabled = false;
        /** Validated client id ("" if none). */
        QString ClientId;
        /** Bumped when the configuration changes (reconnect). */
        int ConfigGeneration = 0;
        /** Latest wanted activity. */
        std::optional<DiscordActivity> Wanted;
        /** Wanted changed since the last send. */
        bool bDirty = false;
        /** Last reported status. */
        Status LastStatus = Status::Off;
        /** The pipe (HANDLE), worker thread only. */
        void* Pipe = nullptr;
        /** Worker. Last member: stopped and joined first. */
        std::jthread Worker;
    };
} // namespace unsignedhx
