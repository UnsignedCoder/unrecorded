#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** Who a pipe client is (engine/Public/Platform/Win/ProcessIdentity.h: SIDs and image paths are Windows-only). */
    struct ProcessIdentity;

    /**
     * @brief One connected pipe client. Write() is thread-safe; lines are newline-terminated by it.
     * @note Owned by the server; callbacks get a shared_ptr that stays valid after Close().
     */
    class McpPipeConnection {
    public:
        virtual ~McpPipeConnection() = default;
        /** @brief Verified identity of the client process (the shim). */
        virtual const ProcessIdentity& GetClient() const = 0;
        /** @brief Sends one line (a newline is appended). False once closed. */
        virtual bool Write(const std::string& Line) = 0;
        /** @brief Disconnects; OnClosed fires once. */
        virtual void Close() = 0;
        /** @brief Connection number (log correlation). */
        virtual std::uint64_t GetId() const = 0;
    };

    /** @brief What the server reports. Every callback may run on any server thread. */
    struct McpPipeCallbacks {
        /**
         * Decides whether a connected client may stay (identity verified by the server: same
         * session, same user, local). False closes it before any byte is read.
         */
        std::function<bool(const ProcessIdentity& Client)> AcceptClient;
        /** A client connected and was accepted. */
        std::function<void(const std::shared_ptr<McpPipeConnection>& Connection)> OnConnected;
        /** One line arrived (without the newline; a trailing CR is removed). */
        std::function<void(const std::shared_ptr<McpPipeConnection>& Connection, std::string Line)> OnLine;
        /** The connection ended (client hung up, Close(), oversize line, server stop). */
        std::function<void(const std::shared_ptr<McpPipeConnection>& Connection)> OnClosed;
        /**
         * The pipe name already existed when we tried to create it: another process got there first
         * (squatting). A security event: the user is alerted and MCP stays off (no fallback name).
         */
        std::function<void(const std::string& Detail)> OnSquatDetected;
    };

    /** @brief Limits. */
    struct McpPipeOptions {
        /** Full pipe name, UTF-8 (`ShimProtocol::PipeName` in Platform/Win/ShimPipe.h, converted). */
        std::string PipeName;
        /** Concurrent connections (AI_AND_MCP: 4). */
        int MaxConnections = 4;
        /** Largest line; a longer one closes the connection. */
        std::size_t MaxLineBytes = 1024 * 1024;
    };

    /**
     * @brief The MCP named-pipe server (plan 13.3, ADR-0013, ADR-0114).
     *
     * - The **first** instance is created with `FILE_FLAG_FIRST_PIPE_INSTANCE`: if the name
     *   exists, someone else owns it, which is reported through OnSquatDetected and Start() fails.
     * - Security descriptor: protected DACL with one allow ACE for the current user's SID and
     *   explicit deny ACEs for Network and Anonymous logons, plus a Medium mandatory label with
     *   no-write-up (Low-IL sandboxes of the same user can't connect). No Everyone ACE at all: an
     *   explicit deny for Everyone would also deny the owner, so it is implicit (M13-03).
     * - `PIPE_REJECT_REMOTE_CLIENTS`, plus `GetNamedPipeClientComputerName` must fail (local).
     * - Each client must be in our session and run as our user; then AcceptClient decides.
     * - Byte mode, newline framing, overlapped I/O, one reader thread per connection.
     *
     * @note Windows only. Stop() (or the destructor) closes every connection.
     */
    class McpPipeServer {
    public:
        /** @brief Builds a stopped server. */
        McpPipeServer(McpPipeOptions InOptions, McpPipeCallbacks InCallbacks);
        ~McpPipeServer();
        McpPipeServer(const McpPipeServer&) = delete;
        McpPipeServer& operator=(const McpPipeServer&) = delete;

        /**
         * @brief Creates the first pipe instance and starts listening.
         * @return InvalidState when squatted (OnSquatDetected already fired), IoError otherwise.
         */
        Result<void> Start();
        /** @brief Stops listening and closes every connection (blocks until threads end). */
        void Stop();
        /** @brief Listening? */
        bool IsRunning() const { return bRunning.load(); }
        /** @brief Connections currently open. */
        int GetConnectionCount() const;

        /** @brief The SDDL used for the pipe (tests check it). UTF-8 in and out (SIDs and SDDL are ASCII). */
        static std::string SecurityDescriptorFor(std::string_view UserSid);

    private:
        class Connection;
        /** Accept loop. */
        void Listen(std::stop_token Stop);
        /** Reader loop of one connection. */
        void Serve(std::shared_ptr<Connection> Conn);

        /** Options. */
        McpPipeOptions Options;
        /** Callbacks. */
        McpPipeCallbacks Callbacks;
        /** Running flag. */
        std::atomic<bool> bRunning{false};
        /** Manual-reset event that stops every wait (HANDLE). */
        void* StopEvent = nullptr;
        /** The next pipe instance waiting for a client (HANDLE); owned by Listen. */
        void* PendingPipe = nullptr;
        /** Guards Connections and Readers. */
        mutable std::mutex Mutex;
        /** Open connections. */
        std::vector<std::shared_ptr<Connection>> Connections;
        /** Reader threads. */
        std::vector<std::jthread> Readers;
        /** Accept thread (declared last: joined first). */
        std::jthread Listener;
    };
} // namespace unsignedhx
