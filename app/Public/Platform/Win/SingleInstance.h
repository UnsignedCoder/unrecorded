#pragma once
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief One running app per user session; later launches hand their arguments to it
     *        (plan 9.5).
     *
     * - A named mutex `Local\<AppId>.<user SID>` decides who is first. `Local\` is per logon
     *   session, and the SID keeps "run as another user" in the same session apart.
     * - The first instance listens on `\\.\pipe\<AppId>.<SID>.<session id>`, created with
     *   FILE_FLAG_FIRST_PIPE_INSTANCE (a pre-created pipe of the same name makes us fail rather
     *   than share it), PIPE_REJECT_REMOTE_CLIENTS and a DACL that grants only the current
     *   user. Messages are at most MaxMessage bytes; one message per connection.
     * - A later instance connects with SECURITY_IDENTIFICATION (the server can't impersonate
     *   it), checks that the pipe's server process is this same executable in this session,
     *   calls AllowSetForegroundWindow for it (so the first one can come to the front), writes
     *   its message and exits.
     *
     * The payload is opaque bytes here; the caller encodes validated arguments and the receiver
     * validates them again (LaunchArguments, LinkRouter): the pipe is a trust boundary too.
     *
     * @note The listener runs on its own thread; OnMessage is called there.
     */
    class SingleInstance {
    public:
        /** Largest message accepted. */
        static constexpr std::size_t MaxMessage = 8 * 1024;

        /** What Claim decided. */
        enum class Role { Primary, Secondary };

        ~SingleInstance();
        SingleInstance(const SingleInstance&) = delete;
        SingleInstance& operator=(const SingleInstance&) = delete;

        /**
         * @brief Takes the per-user mutex.
         * @param AppId A stable name without backslashes ("Unrecorded").
         * @param OutPrimary Set when this process is the first one (keep it alive for the app's lifetime).
         * @return Primary or Secondary; an error if the mutex couldn't be created (then run as if primary, without forwarding).
         */
        static Result<Role> Claim(const std::wstring& AppId, std::unique_ptr<SingleInstance>& OutPrimary);

        /**
         * @brief Sends a message to the first instance (secondary side).
         * @param AppId Same as Claim.
         * @param Payload At most MaxMessage bytes.
         * @param TimeoutMs How long to wait for the first instance's pipe.
         */
        static Result<void> Forward(const std::wstring& AppId, const std::string& Payload, unsigned TimeoutMs = 3000);

        /**
         * @brief Starts listening (primary side). Each message goes to OnMessage on the listener thread.
         * @return An error if the pipe couldn't be created (another process holds the name).
         */
        Result<void> Listen(std::function<void(std::string)> OnMessage);

        /** @brief "<AppId>.<SID>": the per-user part of the mutex and pipe names (tests). */
        static Result<std::wstring> UserScopedName(const std::wstring& AppId);

    private:
        SingleInstance() = default;
        /** The listener loop (ConnectNamedPipe / ReadFile, overlapped, stops on StopEvent). */
        void Run(std::stop_token Stop, std::function<void(std::string)> OnMessage);

        /** The pipe name (\\.\pipe\...). */
        std::wstring PipeName;
        /** The mutex (HANDLE). */
        void* Mutex = nullptr;
        /** Manual-reset event set to stop the listener (HANDLE). */
        void* StopEvent = nullptr;
        /** The pipe instance (HANDLE), created by Listen. */
        void* Pipe = nullptr;
        /** Listener thread. */
        std::jthread Listener;
    };
} // namespace unsignedhx
