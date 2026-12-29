#include <gtest/gtest.h>

#include <chrono>
#include <random>
#include <string>
#include <vector>

#include "engine/Public/Assistant/SseParser.h"

using namespace unsignedhx;

// Plan 13.7 / 13.10: our own SSE parser, spec cases plus a deterministic fuzz (seeded random
// streams and chunkings, invariant checks). tests/fuzz/SseParserFuzz.cpp is the libFuzzer entry.

namespace {
    std::vector<SseEvent> ParseAll(const std::string& Stream, const std::size_t ChunkSize = 0, SseLimits Limits = {}, Result<void>* OutResult = nullptr) {
        std::vector<SseEvent> Events;
        SseParser Parser([&](const SseEvent& E) {
            Events.push_back(E);
            return true;
        }, Limits);
        Result<void> Last;
        if (ChunkSize == 0) {
            Last = Parser.Feed(Stream);
        } else {
            for (std::size_t I = 0; I < Stream.size() && Last; I += ChunkSize) {
                Last = Parser.Feed(std::string_view(Stream).substr(I, ChunkSize));
            }
        }
        if (Last) {
            Last = Parser.Finish();
        }
        if (OutResult) {
            *OutResult = Last;
        }
        return Events;
    }
} // namespace

TEST(SseParser, ParsesEventsDataLinesAndComments) {
    const std::string Stream = ": keep-alive\n"
                               "event: message_start\n"
                               "data: {\"a\":1}\n"
                               "\n"
                               "data: line one\n"
                               "data:line two\n"
                               "id: 7\n"
                               "retry: 1\n"
                               "\n";
    const auto Events = ParseAll(Stream);
    ASSERT_EQ(Events.size(), 2u);
    EXPECT_EQ(Events[0].Event, "message_start");
    EXPECT_EQ(Events[0].Data, "{\"a\":1}");
    EXPECT_EQ(Events[1].Event, "") << "event name resets after dispatch";
    EXPECT_EQ(Events[1].Data, "line one\nline two");
    EXPECT_EQ(Events[1].Id, "7");
}

TEST(SseParser, AllLineEndingsAndSplitsGiveTheSameEvents) {
    const std::string Lf = "event: a\ndata: 1\n\nevent: b\ndata: 2\n\n";
    const std::string CrLf = "event: a\r\ndata: 1\r\n\r\nevent: b\r\ndata: 2\r\n\r\n";
    const std::string Cr = "event: a\rdata: 1\r\revent: b\rdata: 2\r\r";
    for (const std::string& Stream : {Lf, CrLf, Cr}) {
        for (const std::size_t Chunk : {0, 1, 2, 3, 7}) {
            const auto Events = ParseAll(Stream, Chunk);
            ASSERT_EQ(Events.size(), 2u) << "chunk " << Chunk;
            EXPECT_EQ(Events[0].Event, "a");
            EXPECT_EQ(Events[1].Data, "2");
        }
    }
}

// ADR-0236: an empty chunk between the CR and the LF of a CRLF reset the CR state, so the LF
// read as a blank line and dispatched the event early: one event became two.
TEST(SseParser, ACrLfSplitByAnEmptyChunkIsStillOneLineEnding) {
    std::vector<SseEvent> Events;
    SseParser Parser([&](const SseEvent& E) {
        Events.push_back(E);
        return true;
    });
    ASSERT_TRUE(Parser.Feed("data: a\r"));
    ASSERT_TRUE(Parser.Feed(""));
    ASSERT_TRUE(Parser.Feed("\ndata: b\r\n\r\n"));
    ASSERT_TRUE(Parser.Finish());
    ASSERT_EQ(Events.size(), 1u);
    EXPECT_EQ(Events[0].Data, "a\nb");
}

// Every way of cutting a CRLF stream into three chunks (empty ones included) gives the events
// of the whole stream (WHATWG SSE: line endings are CRLF, LF or CR, wherever the chunks fall).
TEST(SseParser, EveryThreeWayChunkingMatchesTheWholeStream) {
    const std::string Stream = "event: e\r\ndata: one\r\ndata: two\r\n\r\n: c\r\rdata: three\n\ndata: four\r\n\r\n";
    const auto Whole = ParseAll(Stream);
    ASSERT_EQ(Whole.size(), 3u);
    EXPECT_EQ(Whole[0].Data, "one\ntwo");
    for (std::size_t A = 0; A <= Stream.size(); ++A) {
        for (std::size_t B = A; B <= Stream.size(); ++B) {
            std::vector<SseEvent> Events;
            SseParser Parser([&](const SseEvent& E) {
                Events.push_back(E);
                return true;
            });
            const std::string_view View(Stream);
            ASSERT_TRUE(Parser.Feed(View.substr(0, A)));
            ASSERT_TRUE(Parser.Feed(View.substr(A, B - A)));
            ASSERT_TRUE(Parser.Feed(View.substr(B)));
            ASSERT_TRUE(Parser.Feed(""));
            ASSERT_TRUE(Parser.Finish());
            ASSERT_EQ(Events.size(), Whole.size()) << "cuts " << A << ", " << B;
            for (std::size_t I = 0; I < Events.size(); ++I) {
                ASSERT_EQ(Events[I].Data, Whole[I].Data) << "cuts " << A << ", " << B;
                ASSERT_EQ(Events[I].Event, Whole[I].Event) << "cuts " << A << ", " << B;
                ASSERT_EQ(Events[I].Id, Whole[I].Id) << "cuts " << A << ", " << B;
            }
        }
    }
}

TEST(SseParser, SkipsTheBomAndDropsAnUnterminatedLastEvent) {
    const auto Events = ParseAll("\xEF\xBB\xBF" "data: x\n\ndata: half");
    ASSERT_EQ(Events.size(), 1u);
    EXPECT_EQ(Events[0].Data, "x");
    EXPECT_TRUE(ParseAll("data: no blank line\n").empty()) << "a truncated stream never completes an event";
    EXPECT_TRUE(ParseAll("event: only-a-name\n\n").empty()) << "no data, no dispatch";
}

TEST(SseParser, CapsAreStickyErrors) {
    Result<void> R;
    ParseAll(std::string(300'000, 'a'), 1000, {}, &R);
    ASSERT_FALSE(R);
    EXPECT_NE(R.error().Message.find("line"), std::string::npos);

    std::string ManyData;
    for (int I = 0; I < 2000; ++I) {
        ManyData += "data: " + std::string(1000, 'x') + "\n"; // never a blank line: one ever-growing event
    }
    ParseAll(ManyData, 4096, {}, &R);
    ASSERT_FALSE(R);
    EXPECT_NE(R.error().Message.find("event"), std::string::npos);

    SseParser Parser([](const SseEvent&) { return true; }, SseLimits{.MaxStreamBytes = 10});
    EXPECT_FALSE(Parser.Feed("data: 0123456789\n\n"));
    EXPECT_FALSE(Parser.Feed("data: ok\n\n")) << "sticky: nothing after a failure";
}

TEST(SseParser, ConsumerCanStopTheStream) {
    int Seen = 0;
    SseParser Parser([&](const SseEvent&) { return ++Seen < 2; });
    EXPECT_FALSE(Parser.Feed("data: 1\n\ndata: 2\n\ndata: 3\n\n"));
    EXPECT_EQ(Seen, 2);
}

TEST(SseParser, OneByteChunksOfAHugeLineStayLinear) {
    // httpx-style quadratic rescans (CVE-2026-84378 class): 200 KB in 1-byte chunks must be fast.
    std::string Stream = "data: " + std::string(200'000, 'y') + "\n\n";
    const auto Start = std::chrono::steady_clock::now();
    const auto Events = ParseAll(Stream, 1);
    const auto Ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
    ASSERT_EQ(Events.size(), 1u);
    EXPECT_EQ(Events[0].Data.size(), 200'000u);
    EXPECT_LT(Ms, 2000) << "linear time";
}

TEST(SseParser, FuzzRandomStreamsKeepInvariants) {
    // Deterministic fuzz: random bytes biased towards SSE syntax, random chunkings. Invariants:
    // no crash; same events (name, data and id) whatever the chunking; caps hold; ids never
    // contain NUL. The NUL pieces are built with an explicit length: a "\x00" literal is empty.
    std::mt19937 Random(1337);
    const std::vector<std::string> Pieces = {"data:", "data: ", "event:", "id:", "retry:", ":", "\n", "\r", "\r\n", "\n\n", "\xEF\xBB\xBF",
                                             "{\"type\":\"x\"}", std::string(1, '\0'), "id: 7\n", std::string("id: a\0b\n", 8), "\xFF", "abc", std::string(64, 'z')};
    const SseLimits Limits{.MaxLineBytes = 512, .MaxEventBytes = 2048, .MaxStreamBytes = 1 << 20};
    for (int Round = 0; Round < 3000; ++Round) {
        std::string Stream;
        const int Parts = static_cast<int>(Random() % 60);
        for (int P = 0; P < Parts; ++P) {
            if (Random() % 5 == 0) {
                Stream += static_cast<char>(Random() % 256);
            } else {
                Stream += Pieces[Random() % Pieces.size()];
            }
        }
        Result<void> Whole;
        Result<void> Split;
        const auto A = ParseAll(Stream, 0, Limits, &Whole);
        const auto B = ParseAll(Stream, 1 + Random() % 9, Limits, &Split);
        ASSERT_EQ(Whole.has_value(), Split.has_value()) << "round " << Round;
        if (Whole) {
            ASSERT_EQ(A.size(), B.size()) << "round " << Round;
            for (std::size_t I = 0; I < A.size(); ++I) {
                ASSERT_EQ(A[I].Data, B[I].Data);
                ASSERT_EQ(A[I].Event, B[I].Event);
                ASSERT_EQ(A[I].Id, B[I].Id);
                ASSERT_LE(A[I].Data.size(), Limits.MaxEventBytes);
                ASSERT_EQ(A[I].Id.find('\0'), std::string::npos);
            }
        }
    }
}
