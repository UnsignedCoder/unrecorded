#pragma once
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief One Server-Sent Event, as dispatched (WHATWG HTML "event stream interpretation"). */
    struct SseEvent {
        /** `event:` field; empty means "message". */
        std::string Event;
        /** `data:` lines joined with "\n" (the final newline removed). */
        std::string Data;
        /** Last `id:` seen (kept across events, as the spec says). */
        std::string Id;
    };

    /** @brief Size caps for one stream. Defaults fit every provider event we parse with a wide margin. */
    struct SseLimits {
        /** Longest single line, terminator excluded. */
        std::size_t MaxLineBytes = 256 * 1024;
        /** Largest data buffer of one event (all its `data:` lines). */
        std::size_t MaxEventBytes = 1024 * 1024;
        /** Total bytes the stream may deliver. */
        std::size_t MaxStreamBytes = 16 * 1024 * 1024;
    };

    /**
     * @brief Our own incremental SSE parser for the assistant's streaming responses (plan 13.7,
     *        AI_AND_MCP §3 "own SSE parser, with line and event size caps, fuzzed").
     *
     * Feed() takes arbitrary chunks (one byte or a megabyte) and calls the sink for each complete
     * event. Follows the WHATWG rules: CRLF, LF and lone CR all end a line (a CR at the end of a
     * chunk is remembered so a CRLF split across chunks is one terminator); a UTF-8 BOM at the very
     * start is skipped; `:` lines are comments; a field without a colon has an empty value; one
     * leading space after the colon is removed; `retry` is ignored (we never reconnect on our own);
     * an `id` containing NUL is ignored; a blank line dispatches, and an event with no data is not
     * dispatched.
     *
     * Hardening (precedents: undici EventSource unbounded growth GHSA-4qv8-2p9j-2685, quadratic
     * rescans in Python SSE parsers):
     * - **linear time**: each byte is looked at once; the pending line is never rescanned
     * - **caps**: line, event and stream sizes (SseLimits). Going over one is a sticky error:
     *   every later Feed() fails too, so a caller can't accidentally keep going
     * - a sink that returns false stops the parser (cancel, tool cap), also sticky
     *
     * @note Not thread-safe; one parser per stream.
     */
    class SseParser {
    public:
        /** @brief Receives each event; return false to stop parsing (Feed then returns Cancelled). */
        using Sink = std::function<bool(const SseEvent&)>;

        /**
         * @param InSink Event callback.
         * @param InLimits Size caps.
         */
        explicit SseParser(Sink InSink, SseLimits InLimits = {});

        /**
         * @brief Parses the next chunk.
         * @return Ok, or IoError on a cap (message says which), Cancelled if the sink stopped, and
         *         the same error again on every call after a failure.
         */
        Result<void> Feed(std::string_view Chunk);

        /**
         * @brief End of stream. A trailing event without its blank line is discarded (as the spec
         *        says), so a truncated stream can never complete a half-received event.
         * @return The sticky error, if any.
         */
        Result<void> Finish();

        /** @brief Bytes accepted so far. */
        std::size_t GetBytesSeen() const { return BytesSeen; }

    private:
        /** Processes one complete line (without its terminator). */
        bool ProcessLine(std::string_view Line);
        /** Records a sticky failure and returns it. */
        Result<void> Fail(ErrorCode Code, const char* Message);

        /** Event callback. */
        Sink OnEvent;
        /** Caps. */
        SseLimits Limits;
        /** The incomplete line carried between chunks. */
        std::string Pending;
        /** The event being assembled. */
        SseEvent Current;
        /** At least one data line was seen for Current. */
        bool bHasData = false;
        /** Last chunk ended in CR: a leading LF in the next chunk belongs to it. */
        bool bLastWasCr = false;
        /** Still at the stream start (BOM check). */
        bool bAtStart = true;
        /** Total bytes. */
        std::size_t BytesSeen = 0;
        /** Sticky failure (ErrorCode::None while healthy). */
        ErrorCode FailedCode = ErrorCode::None;
        /** Message for the sticky failure. */
        std::string FailedMessage;
    };
} // namespace unsignedhx
