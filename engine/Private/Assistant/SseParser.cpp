#include "engine/Public/Assistant/SseParser.h"

#include <format>

namespace unsignedhx {

SseParser::SseParser(Sink InSink, const SseLimits InLimits) : OnEvent(std::move(InSink)), Limits(InLimits) {}

Result<void> SseParser::Fail(const ErrorCode Code, const char* Message) {
    if (FailedCode == ErrorCode::None) {
        FailedCode = Code;
        FailedMessage = Message;
    }
    return MakeError(FailedCode, FailedMessage);
}

Result<void> SseParser::Feed(std::string_view Chunk) {
    if (FailedCode != ErrorCode::None) {
        return MakeError(FailedCode, FailedMessage);
    }
    if (Chunk.size() > Limits.MaxStreamBytes - std::min(BytesSeen, Limits.MaxStreamBytes)) {
        return Fail(ErrorCode::IoError, "SSE stream exceeded its size cap");
    }
    BytesSeen += Chunk.size();
    if (Chunk.empty()) {
        // Nothing to see, and the CR state must survive: "a\r" + "" + "\n" is one CRLF, not a
        // CR then an LF (WHATWG SSE: CRLF is a single line ending). Resetting it here dispatched
        // the event early and split it in two (ADR-0236).
        return {};
    }

    if (bLastWasCr && Chunk.front() == '\n') {
        Chunk.remove_prefix(1); // the LF of a CRLF split across two chunks
    }
    bLastWasCr = false;

    // Each byte is examined once: find the next terminator from the current position only.
    std::size_t Start = 0;
    while (Start < Chunk.size()) {
        const std::size_t End = Chunk.find_first_of("\r\n", Start);
        if (End == std::string_view::npos) {
            const std::size_t Tail = Chunk.size() - Start;
            if (Pending.size() + Tail > Limits.MaxLineBytes) {
                return Fail(ErrorCode::IoError, "SSE line exceeded its size cap");
            }
            Pending.append(Chunk.substr(Start));
            break;
        }
        const std::string_view Segment = Chunk.substr(Start, End - Start);
        if (Pending.size() + Segment.size() > Limits.MaxLineBytes) {
            return Fail(ErrorCode::IoError, "SSE line exceeded its size cap");
        }
        bool bOk = true;
        if (Pending.empty()) {
            bOk = ProcessLine(Segment);
        } else {
            Pending.append(Segment);
            bOk = ProcessLine(Pending);
            Pending.clear();
        }
        if (!bOk) {
            return MakeError(FailedCode, FailedMessage);
        }
        Start = End + 1;
        if (Chunk[End] == '\r') {
            if (Start < Chunk.size()) {
                if (Chunk[Start] == '\n') {
                    ++Start;
                }
            } else {
                bLastWasCr = true;
            }
        }
    }
    return {};
}

bool SseParser::ProcessLine(std::string_view Line) {
    if (bAtStart) {
        bAtStart = false;
        if (Line.starts_with("\xEF\xBB\xBF")) {
            Line.remove_prefix(3);
        }
    }
    if (Line.empty()) {
        // Dispatch. An event with no data lines is dropped (spec), but the event name resets.
        if (bHasData) {
            const bool bContinue = OnEvent ? OnEvent(Current) : true;
            if (!bContinue) {
                (void)Fail(ErrorCode::Cancelled, "SSE stream stopped by its consumer");
                return false;
            }
        }
        Current.Event.clear();
        Current.Data.clear();
        bHasData = false;
        return true;
    }
    if (Line.front() == ':') {
        return true; // comment (keep-alive)
    }
    std::string_view Field = Line;
    std::string_view Value;
    if (const std::size_t Colon = Line.find(':'); Colon != std::string_view::npos) {
        Field = Line.substr(0, Colon);
        Value = Line.substr(Colon + 1);
        if (!Value.empty() && Value.front() == ' ') {
            Value.remove_prefix(1);
        }
    }
    if (Field == "data") {
        const std::size_t Extra = Value.size() + (bHasData ? 1 : 0);
        if (Current.Data.size() + Extra > Limits.MaxEventBytes) {
            (void)Fail(ErrorCode::IoError, "SSE event exceeded its size cap");
            return false;
        }
        if (bHasData) {
            Current.Data += '\n';
        }
        Current.Data.append(Value);
        bHasData = true;
    } else if (Field == "event") {
        Current.Event.assign(Value.substr(0, std::min<std::size_t>(Value.size(), 256)));
    } else if (Field == "id") {
        if (Value.find('\0') == std::string_view::npos) {
            Current.Id.assign(Value.substr(0, std::min<std::size_t>(Value.size(), 256)));
        }
    }
    // "retry" and unknown fields are ignored.
    return true;
}

Result<void> SseParser::Finish() {
    if (FailedCode != ErrorCode::None) {
        return MakeError(FailedCode, FailedMessage);
    }
    // An unterminated last line or event is discarded, never dispatched half-received.
    Pending.clear();
    Current.Data.clear();
    bHasData = false;
    return {};
}

} // namespace unsignedhx
