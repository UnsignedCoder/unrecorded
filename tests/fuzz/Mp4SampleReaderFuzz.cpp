// libFuzzer entry for Mp4SampleReader, the fMP4/MP4 reader in front of AMediaCodec (14.1.5,
// ADR-0256). Build with -DYTM_BUILD_FUZZERS=ON (MSVC /fsanitize=fuzzer /fsanitize=address),
// then run e.g.
//   build\win-debug\tests\fuzz\ytm_fuzz_mp4.exe -max_total_time=60 -max_len=65536
// Seed it with any small .m4a (or let it start from nothing: the reader's first checks are cheap).
// The always-on version is the deterministic mutation loop in Mp4SampleReaderTests.
// Invariants checked: no crash or sanitizer report; every error is DecodeError; every sample
// lies inside the input, has its size of payload and a non-zero duration; the walk ends;
// seeks keep the same rules.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include "engine/Public/Audio/Mp4SampleReader.h"

namespace {
    /** The fuzz input as a byte source. */
    class InputSource final : public unsignedhx::IByteSource {
    public:
        InputSource(const std::uint8_t* InData, std::size_t InSize) : Data(InData), Bytes(InSize) {}
        unsignedhx::Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override {
            if (Offset >= Bytes) {
                return std::size_t{0};
            }
            const std::size_t N = std::min<std::size_t>(Out.size(), Bytes - static_cast<std::size_t>(Offset));
            std::memcpy(Out.data(), Data + Offset, N);
            return N;
        }
        std::optional<std::uint64_t> Size() const override { return Bytes; }

    private:
        const std::uint8_t* Data;
        std::size_t Bytes;
    };

    void Check(bool bOk) {
        if (!bOk) {
            std::abort();
        }
    }

    /** Reads up to Limit samples; aborts on a broken invariant. */
    void ReadSome(unsignedhx::Mp4SampleReader& Reader, std::size_t Size, std::uint64_t Limit) {
        unsignedhx::Mp4Sample Sample;
        std::vector<std::uint8_t> Payload;
        for (std::uint64_t I = 0; I < Limit; ++I) {
            unsignedhx::Result<bool> Got = Reader.Next(Sample, Payload);
            if (!Got) {
                Check(Got.error().Code == unsignedhx::ErrorCode::DecodeError);
                return;
            }
            if (!*Got) {
                return;
            }
            Check(Sample.Size >= 1 && Sample.Offset + Sample.Size <= Size && Payload.size() == Sample.Size && Sample.Duration > 0);
        }
    }
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* Data, const std::size_t Size) {
    auto Source = std::make_shared<InputSource>(Data, Size);
    unsignedhx::Result<std::unique_ptr<unsignedhx::Mp4SampleReader>> Reader = unsignedhx::Mp4SampleReader::Open(Source);
    if (!Reader) {
        Check(Reader.error().Code == unsignedhx::ErrorCode::DecodeError);
        return 0;
    }
    // Every sample takes at least one byte, so more samples than bytes would be a loop.
    ReadSome(**Reader, Size, Size + 1);
    const std::uint64_t Duration = (*Reader)->GetTrack().Duration;
    for (const std::uint64_t Target : {std::uint64_t{0}, Duration / 2, Duration > 0 ? Duration - 1 : 0, Duration + 1}) {
        unsignedhx::Result<std::uint64_t> Landed = (*Reader)->Seek(Target);
        if (!Landed) {
            Check(Landed.error().Code == unsignedhx::ErrorCode::DecodeError);
            continue;
        }
        ReadSome(**Reader, Size, 4);
    }
    return 0;
}
