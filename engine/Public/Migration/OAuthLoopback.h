#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief How the loopback redirect listener behaves. */
    struct OAuthLoopbackOptions {
        /**
         * Port on 127.0.0.1. 0 = let Windows pick (works when the Spotify app registered the
         * redirect URI without a port, which Spotify allows for loopback literals).
         */
        std::uint16_t Port = 0;
        /** Path of the redirect ("/callback"). Other paths get 404 and are ignored. */
        std::string Path = "/callback";
        /** How long to wait for the browser to come back. */
        std::chrono::milliseconds Timeout{std::chrono::minutes{3}};
        /** The `state` sent in the authorization request; a callback with any other value is refused. */
        std::string ExpectedState;
        /**
         * Requests with a wrong state, a wrong path or garbage before the listener gives up;
         * 0 (the default) = never, only the timeout ends the wait. Any web page open in the
         * user's browser can send requests to 127.0.0.1, so a limit would let it cancel the sign-in.
         */
        int MaxStrayRequests = 0;
    };

    /**
     * @brief The OAuth redirect target for a desktop app: a one-shot HTTP listener on
     *        `http://127.0.0.1:<port>/callback` (ADR-0192, RFC 8252 §7.3).
     *
     * Security properties (docs/SECURITY.md "Migration and sync"):
     * - binds the literal 127.0.0.1 only (never 0.0.0.0, never `localhost`, which a hosts file can
     *   redirect; Spotify refuses `localhost` too), with `SO_EXCLUSIVEADDRUSE` so no other process
     *   can share the port;
     * - **single use**: the first callback with the right `state` ends it and the socket closes, so
     *   a second request is refused by the OS; WaitForCode() can't be called twice;
     * - the `state` is compared in constant time; a request with a wrong or missing state gets a 400
     *   and is ignored (a stray or forged request can't inject an attacker's code, and can't end
     *   the sign-in either: by default no number of strays does);
     * - short timeout (3 minutes by default), and each request head must arrive within 5 s of
     *   wall-clock time and 8 KB; the stop token and the timeout are honoured while reading;
     * - the answer page is a fixed text: nothing from the request is echoed back (no reflected
     *   script), with `Content-Security-Policy: default-src 'none'`, `Cache-Control: no-store`
     *   and `Referrer-Policy: no-referrer`;
     * - the code is never logged (only "callback received").
     *
     * @note Blocking. Call WaitForCode from a worker thread.
     */
    class OAuthLoopbackListener {
    public:
        /**
         * @brief Binds 127.0.0.1:Port and starts listening.
         * @return InvalidArgument for an empty state or a bad path; IoError if the port is taken.
         */
        static Result<std::unique_ptr<OAuthLoopbackListener>> Bind(const OAuthLoopbackOptions& Options);
        ~OAuthLoopbackListener();
        OAuthLoopbackListener(const OAuthLoopbackListener&) = delete;
        OAuthLoopbackListener& operator=(const OAuthLoopbackListener&) = delete;

        /** @brief The bound port. */
        std::uint16_t GetPort() const;
        /** @brief `http://127.0.0.1:<port><path>`: the redirect_uri to send. */
        std::string GetRedirectUri() const;

        /**
         * @brief Waits for the browser's redirect and returns the authorization code.
         * @return The code; Cancelled when the user declined (`error=access_denied`) or Token
         *         fired; Timeout; InvalidState if called a second time or after too many stray
         *         requests; ParseError for a callback without a usable code.
         */
        Result<std::string> WaitForCode(const std::stop_token& Token);

        /**
         * @brief Pure parser for one request (exposed for tests).
         * @param RequestHead "GET /callback?code=..&state=.. HTTP/1.1" plus headers.
         * @param Path Expected path.
         * @param OutCode Decoded `code` of a matching request (empty if absent).
         * @param OutState Decoded `state`.
         * @param OutError Decoded `error` (Spotify sends `access_denied` when the user declines).
         * @return 200 when the path matches a GET, else the HTTP status to answer with.
         */
        static int ParseRequestLine(const std::string& RequestHead, const std::string& Path, std::string& OutCode, std::string& OutState, std::string& OutError);

    private:
        OAuthLoopbackListener() = default;
        struct Impl;
        std::unique_ptr<Impl> Pimpl;
    };
} // namespace unsignedhx
