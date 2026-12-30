#pragma once
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace unsignedhx {
    /**
     * @brief Engine-wide error codes.
     *
     * The engine never throws across module boundaries. Fallible calls return
     * Result<T>, and callers switch on the code to decide whether to retry,
     * re-authenticate, fall back or surface the error to the UI.
     *
     * @see Result, Error
     */
    enum class ErrorCode : std::uint16_t {
        None = 0,
        Unknown,
        InvalidArgument,
        InvalidState,
        NotFound,
        IoError,
        ParseError,
        SchemaViolation,
        Cancelled,
        Timeout,
        // --- Network ---
        NetworkUnavailable,
        HttpError,
        RateLimited,
        // --- Auth ---
        NotSignedIn,
        AuthExpired,
        Forbidden,
        BotCheck,
        // --- Playback ---
        Unplayable,
        RegionRestricted,
        NeedsFallback,
        DecodeError,
        DeviceError,
        // --- Crypto ---
        CryptoError,
        // --- Platform ---
        /** The WebView2 runtime is missing or older than the minimum we accept (update Edge WebView2). */
        WebViewOutdated,
        /**
         * A stored secret's platform key is gone for good (Android: the Keystore key was deleted
         * or invalidated by a factory reset, a restore to another device or an OEM bug). The
         * blob can never be opened again: callers delete it and start clean (ADR-0287). Appended
         * last so the earlier values keep their numbers.
         */
        KeyLost,
    };

    /** @brief Stable display name for an ErrorCode (used in logs and the UI). */
    std::string_view ErrorCodeToString(ErrorCode Code);

    /**
     * @brief A failure with a machine-readable code and a human-readable message.
     *
     * HttpStatus is set only when the error came from an HTTP response. It lets
     * callers tell a 401 (re-auth) from a 403 (bot check) without parsing text.
     */
    struct Error {
        /** What kind of failure this is. */
        ErrorCode Code = ErrorCode::Unknown;
        /** Context for logs/UI. Never put secrets here (it gets logged). */
        std::string Message;
        /** HTTP status code when relevant, else 0. */
        int HttpStatus = 0;

        /** @brief "Code: message" form for logging. */
        std::string ToString() const;
    };

    /** @brief Value-or-error return type used by every fallible engine API. */
    template <typename T>
    using Result = std::expected<T, Error>;

    /** @brief Shorthand for building the error branch: `return MakeError(ErrorCode::NotFound, "no such playlist");` */
    inline std::unexpected<Error> MakeError(const ErrorCode Code, std::string Message, const int HttpStatus = 0) {
        return std::unexpected<Error>(Error{Code, std::move(Message), HttpStatus});
    }
} // namespace unsignedhx
