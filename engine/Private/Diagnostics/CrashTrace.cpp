#include "engine/Public/Diagnostics/CrashTrace.h"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>

#include "engine/Public/Core/Logger.h"

namespace unsignedhx::CrashTrace {

namespace {
    using Bytes = std::span<const std::uint8_t>;

    /** A bounded protobuf wire-format reader: every read checks the end, nothing allocates. */
    struct Reader {
        const std::uint8_t* P;
        const std::uint8_t* End;

        explicit Reader(Bytes In) : P(In.data()), End(In.data() + In.size()) {}

        bool AtEnd() const { return P >= End; }

        bool Varint(std::uint64_t& Out) {
            Out = 0;
            for (int Shift = 0; Shift < 64; Shift += 7) {
                if (P >= End) {
                    return false;
                }
                const std::uint8_t Byte = *P++;
                Out |= static_cast<std::uint64_t>(Byte & 0x7F) << Shift;
                if ((Byte & 0x80) == 0) {
                    return true;
                }
            }
            return false; // more than 10 bytes
        }

        bool Key(std::uint32_t& Field, std::uint32_t& Wire) {
            std::uint64_t Raw = 0;
            if (!Varint(Raw) || (Raw >> 3) == 0 || (Raw >> 3) > 0x1FFFFFFFu) {
                return false;
            }
            Field = static_cast<std::uint32_t>(Raw >> 3);
            Wire = static_cast<std::uint32_t>(Raw & 7);
            return true;
        }

        bool Length(Bytes& Out) {
            std::uint64_t Size = 0;
            if (!Varint(Size) || Size > static_cast<std::uint64_t>(End - P)) {
                return false;
            }
            Out = Bytes(P, static_cast<std::size_t>(Size));
            P += Size;
            return true;
        }

        bool Skip(const std::uint32_t Wire) {
            std::uint64_t Ignored = 0;
            Bytes Span;
            switch (Wire) {
                case 0: return Varint(Ignored);
                case 1:
                    if (End - P < 8) return false;
                    P += 8;
                    return true;
                case 2: return Length(Span);
                case 5:
                    if (End - P < 4) return false;
                    P += 4;
                    return true;
                default: return false; // groups (3, 4) are deprecated and never in a tombstone
            }
        }
    };

    std::string Text(Bytes In) { return std::string(reinterpret_cast<const char*>(In.data()), In.size()); }

    /** One line, controls escaped, secrets redacted, capped (names and messages from the dump). */
    std::string Clean(Bytes In, const std::size_t Max) {
        std::string Out = Logger::Sanitise(Text(In.first(std::min(In.size(), Max * 4))));
        if (Out.size() > Max) {
            Out.resize(Max);
            Out += "...";
        }
        return Out;
    }

    /** URLs lose their query and fragment ("...videoplayback?sig=..." → "...videoplayback?<redacted>"). */
    std::string StripQueries(std::string Text) {
        for (std::size_t Scheme = Text.find("://"); Scheme != std::string::npos; Scheme = Text.find("://", Scheme + 3)) {
            std::size_t End = Scheme;
            while (End < Text.size() && Text[End] != ' ' && Text[End] != '\'' && Text[End] != '"') {
                ++End;
            }
            const std::size_t Query = Text.find_first_of("?#", Scheme);
            if (Query != std::string::npos && Query < End) {
                Text.replace(Query + 1, End - Query - 1, "<redacted>");
            }
        }
        return Text;
    }

    /** The file name without folders or the "base.apk!" prefix. */
    std::string BaseName(Bytes In) {
        std::string Name = Text(In);
        if (const std::size_t Cut = Name.find_last_of("/!"); Cut != std::string::npos) {
            Name.erase(0, Cut + 1);
        }
        return Clean(Bytes(reinterpret_cast<const std::uint8_t*>(Name.data()), Name.size()), 128);
    }

    /** Walks one message, calling Visit for varint (wire 0) and length-delimited (wire 2) fields. */
    template <typename Fn>
    bool Walk(Bytes In, Fn&& Visit) {
        Reader R(In);
        while (!R.AtEnd()) {
            std::uint32_t Field = 0;
            std::uint32_t Wire = 0;
            if (!R.Key(Field, Wire)) {
                return false;
            }
            if (Wire == 0) {
                std::uint64_t Value = 0;
                if (!R.Varint(Value) || !Visit(Field, Wire, Value, Bytes{})) {
                    return false;
                }
            } else if (Wire == 2) {
                Bytes Span;
                if (!R.Length(Span) || !Visit(Field, Wire, 0, Span)) {
                    return false;
                }
            } else if (!R.Skip(Wire)) {
                return false;
            }
        }
        return true;
    }

    bool ParseFrame(Bytes In, Frame& Out) {
        return Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t Value, Bytes Span) {
            switch (Field) {
                case 1: if (Wire == 0) Out.RelPc = Value; break;
                case 2: if (Wire == 0) Out.Pc = Value; break;
                case 4: if (Wire == 2) Out.FunctionName = Clean(Span, 256); break;
                case 5: if (Wire == 0) Out.FunctionOffset = Value; break;
                case 6: if (Wire == 2) Out.FileName = BaseName(Span); break;
                case 8: if (Wire == 2) Out.BuildId = Clean(Span, 80); break;
                default: break;
            }
            return true;
        });
    }

    struct ThreadInfo {
        std::int32_t Id = 0;
        std::string Name;
        std::vector<Frame> Frames;
    };

    bool ParseThread(Bytes In, ThreadInfo& Out) {
        return Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t Value, Bytes Span) {
            if (Field == 1 && Wire == 0) {
                Out.Id = static_cast<std::int32_t>(Value);
            } else if (Field == 2 && Wire == 2) {
                Out.Name = Clean(Span, 64);
            } else if (Field == 4 && Wire == 2 && Out.Frames.size() < MaxFrames) {
                Frame F;
                if (!ParseFrame(Span, F)) {
                    return false;
                }
                Out.Frames.push_back(std::move(F));
            }
            return true;
        });
    }

    bool ParseSignal(Bytes In, Tombstone& Out) {
        return Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t Value, Bytes Span) {
            switch (Field) {
                case 1: if (Wire == 0) Out.SignalNumber = static_cast<std::int32_t>(Value); break;
                case 2: if (Wire == 2) Out.SignalName = Clean(Span, 32); break;
                case 3: if (Wire == 0) Out.SignalCode = static_cast<std::int32_t>(Value); break;
                case 4: if (Wire == 2) Out.SignalCodeName = Clean(Span, 64); break;
                case 8: if (Wire == 0) Out.bHasFaultAddress = Value != 0; break;
                case 9: if (Wire == 0) Out.FaultAddress = Value; break;
                default: break;
            }
            return true;
        });
    }

    bool ParseCause(Bytes In, std::string& Out) {
        return Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t, Bytes Span) {
            if (Field == 1 && Wire == 2) {
                Out = Clean(Span, 256);
            }
            return true;
        });
    }

    /** A map<uint32, Thread> entry: key 1, value 2. */
    bool ParseThreadEntry(Bytes In, std::uint32_t& Key, Bytes& Value) {
        return Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t V, Bytes Span) {
            if (Field == 1 && Wire == 0) {
                Key = static_cast<std::uint32_t>(V);
            } else if (Field == 2 && Wire == 2) {
                Value = Span;
            }
            return true;
        });
    }
} // namespace

Result<Tombstone> ParseTombstone(const std::span<const std::uint8_t> In) {
    if (In.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "empty tombstone");
    }
    if (In.size() > MaxTombstoneBytes) {
        return MakeError(ErrorCode::InvalidArgument, "tombstone too large");
    }
    Tombstone Out;
    bool bSignal = false;
    std::vector<std::pair<std::uint32_t, Bytes>> Threads;
    const bool bOk = Walk(In, [&](std::uint32_t Field, std::uint32_t Wire, std::uint64_t Value, Bytes Span) {
        switch (Field) {
            case 5: if (Wire == 0) Out.Pid = static_cast<std::int32_t>(Value); return true;
            case 6: if (Wire == 0) Out.Tid = static_cast<std::int32_t>(Value); return true;
            case 10:
                if (Wire != 2) return true;
                bSignal = true;
                return ParseSignal(Span, Out);
            case 14:
                if (Wire == 2) {
                    const std::string Raw = StripQueries(Text(Span.first(std::min(Span.size(), MaxAbortMessage * 4))));
                    Out.AbortMessage = Clean(Bytes(reinterpret_cast<const std::uint8_t*>(Raw.data()), Raw.size()), MaxAbortMessage);
                }
                return true;
            case 15: {
                if (Wire != 2 || Out.Causes.size() >= 8) return true;
                std::string Cause;
                if (!ParseCause(Span, Cause)) return false;
                if (!Cause.empty()) Out.Causes.push_back(std::move(Cause));
                return true;
            }
            case 16: {
                if (Wire != 2 || Threads.size() >= 4096) return true;
                std::uint32_t Key = 0;
                Bytes Entry;
                if (!ParseThreadEntry(Span, Key, Entry)) return false;
                Threads.emplace_back(Key, Entry);
                return true;
            }
            default: return true;
        }
    });
    if (!bOk) {
        return MakeError(ErrorCode::InvalidArgument, "malformed tombstone");
    }
    if (!bSignal || Out.Tid == 0) {
        return MakeError(ErrorCode::InvalidArgument, "not a tombstone (no signal or thread id)");
    }
    for (const auto& [Key, Value] : Threads) {
        if (static_cast<std::int32_t>(Key) != Out.Tid) {
            continue;
        }
        ThreadInfo Thread;
        if (!ParseThread(Value, Thread)) {
            return MakeError(ErrorCode::InvalidArgument, "malformed crashing thread");
        }
        Out.ThreadName = std::move(Thread.Name);
        Out.Frames = std::move(Thread.Frames);
        break;
    }
    return Out;
}

std::string Format(const Tombstone& Crash) {
    std::string Out = "Native crash (tombstone)\n";
    Out += std::format("Signal {} ({}), code {} ({})", Crash.SignalNumber, Crash.SignalName.empty() ? "?" : Crash.SignalName, Crash.SignalCode,
                       Crash.SignalCodeName.empty() ? "?" : Crash.SignalCodeName);
    if (Crash.bHasFaultAddress) {
        Out += std::format(", fault addr 0x{:016x}", Crash.FaultAddress);
    }
    Out += "\n";
    if (!Crash.AbortMessage.empty()) {
        Out += "Abort message: '" + Crash.AbortMessage + "'\n";
    }
    for (const std::string& Cause : Crash.Causes) {
        Out += "Cause: " + Cause + "\n";
    }
    Out += std::format("Thread: \"{}\" (tid {}, pid {})\n\nbacktrace:\n", Crash.ThreadName, Crash.Tid, Crash.Pid);
    if (Crash.Frames.empty()) {
        Out += "  (no frames)\n";
    }
    for (std::size_t I = 0; I < Crash.Frames.size(); ++I) {
        const Frame& F = Crash.Frames[I];
        Out += std::format("  #{:02} pc {:016x}  {}", I, F.RelPc, F.FileName.empty() ? "<unknown>" : F.FileName);
        if (!F.FunctionName.empty()) {
            Out += std::format(" ({}+{})", F.FunctionName, F.FunctionOffset);
        }
        if (!F.BuildId.empty()) {
            Out += " (BuildId: " + F.BuildId + ")";
        }
        Out += "\n";
    }
    return Out;
}

std::string AnrMainThread(const std::string_view Trace) {
    std::size_t Start = std::string_view::npos;
    for (std::size_t At = 0; At < Trace.size();) {
        if (Trace.substr(At).starts_with("\"main\" ")) {
            Start = At;
            break;
        }
        const std::size_t Next = Trace.find('\n', At);
        if (Next == std::string_view::npos) {
            break;
        }
        At = Next + 1;
    }
    if (Start == std::string_view::npos) {
        return {};
    }
    std::size_t End = Trace.find("\n\n", Start);
    End = End == std::string_view::npos ? Trace.size() : End + 1;
    std::string_view Block = Trace.substr(Start, std::min(End - Start, MaxAnrBytes));
    // One sanitised line per trace line (control characters escaped, secrets redacted).
    std::string Out;
    while (!Block.empty()) {
        const std::size_t Eol = Block.find('\n');
        const std::string_view Line = Block.substr(0, Eol);
        Out += Logger::Sanitise(Line);
        Out += '\n';
        if (Eol == std::string_view::npos) {
            break;
        }
        Block.remove_prefix(Eol + 1);
    }
    return Out;
}

std::string Summarise(const int Kind, const std::span<const std::uint8_t> In) {
    if (In.empty()) {
        return "No trace was kept for this exit.\n";
    }
    if (Kind == static_cast<int>(TraceKind::NativeCrash)) {
        Result<Tombstone> Crash = ParseTombstone(In);
        if (!Crash) {
            return "The native crash trace couldn't be read: " + Crash.error().Message + "\n";
        }
        return Format(*Crash);
    }
    if (Kind == static_cast<int>(TraceKind::Anr)) {
        const std::string Main = AnrMainThread(std::string_view(reinterpret_cast<const char*>(In.data()), std::min(In.size(), MaxTombstoneBytes)));
        return Main.empty() ? "The ANR trace has no main thread.\n" : "ANR, main thread:\n" + Main;
    }
    return "No trace is read for this kind of exit.\n";
}

} // namespace unsignedhx::CrashTrace
