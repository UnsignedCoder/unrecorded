// libFuzzer entry for the assistant's SSE parser (plan 13.7, 13.10). Build with
// -DYTM_BUILD_FUZZERS=ON (MSVC /fsanitize=fuzzer /fsanitize=address), then run e.g.
//   build\win-debug\tests\fuzz\ytm_fuzz_sse.exe -max_total_time=60 tests\fuzz\corpus\sse
// The first input byte also picks the chunk size, so split CR/LF and split UTF-8 paths are
// reached. It stays part of the parsed input: a seed is parsed exactly as written.
// Invariants checked: no crash or sanitizer report, event data within the cap, chunked parsing
// equal to whole-buffer parsing (event name, data and id).

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Assistant/SseParser.h"

namespace {
    std::vector<std::string> Run(const std::string_view Input, const std::size_t Chunk, bool& bOk) {
        std::vector<std::string> Events;
        const unsignedhx::SseLimits Limits{.MaxLineBytes = 4096, .MaxEventBytes = 8192, .MaxStreamBytes = 1 << 20};
        unsignedhx::SseParser Parser([&](const unsignedhx::SseEvent& E) {
            if (E.Data.size() > Limits.MaxEventBytes) {
                std::abort();
            }
            Events.push_back(E.Event + '\x1f' + E.Data + '\x1f' + E.Id);
            return true;
        }, Limits);
        bOk = true;
        for (std::size_t I = 0; I < Input.size() && bOk; I += Chunk) {
            bOk = Parser.Feed(Input.substr(I, Chunk)).has_value();
        }
        if (bOk) {
            bOk = Parser.Finish().has_value();
        }
        return Events;
    }
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* Data, const std::size_t Size) {
    if (Size == 0) {
        return 0;
    }
    const std::size_t Chunk = 1 + (Data[0] % 16);
    const std::string_view Input(reinterpret_cast<const char*>(Data), Size);
    bool bWhole = false;
    bool bSplit = false;
    const auto A = Run(Input, Input.size() + 1, bWhole);
    const auto B = Run(Input, Chunk, bSplit);
    if (bWhole != bSplit || (bWhole && A != B)) {
        std::abort();
    }
    return 0;
}
