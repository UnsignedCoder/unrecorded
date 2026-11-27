#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /**
     * @brief Hard limits the MP4 validation gate enforces before Media Foundation sees a byte.
     *
     * The numbers are generous for real audio (a YouTube Music `moov` is under 2 KB, a fragment
     * holds about 10 s, an AAC-LC frame is at most 768 bytes per channel) and small enough that a
     * hostile header can't make us allocate or loop much (M6-23, ADR-0142).
     */
    struct Mp4Limits {
        /** Largest `moov` we accept (read whole into memory). */
        static constexpr std::uint64_t MaxMoovBytes = 4ull * 1024 * 1024;
        /** Largest `moof` we accept (read whole into memory). */
        static constexpr std::uint64_t MaxMoofBytes = 1ull * 1024 * 1024;
        /** Largest `sidx` we accept. */
        static constexpr std::uint64_t MaxSidxBytes = 1ull * 1024 * 1024;
        /** Largest `ftyp` / `styp`. */
        static constexpr std::uint64_t MaxTypeBoxBytes = 1024;
        /** Deepest box nesting (moov/trak/mdia/minf/stbl/stsd/mp4a/esds is 8). */
        static constexpr int MaxDepth = 10;
        /** Boxes inside one `moov`, or one `moof`. */
        static constexpr int MaxBoxesPerHeader = 4096;
        /** Top-level boxes in one file (two per fragment). */
        static constexpr std::uint64_t MaxTopLevelBoxes = 200'000;
        /** Entries in any one sample table (stts/stsc/stsz/stco/co64/ctts/stss), or samples in one trun. */
        static constexpr std::uint32_t MaxTableEntries = 1u << 22;
        /** `trun` boxes per `traf`. */
        static constexpr int MaxTrunsPerTraf = 64;
        /** Entries in an edit list. */
        static constexpr std::uint32_t MaxEditListEntries = 16;
        /** Largest single coded sample (AAC-LC stereo tops out at 1536 bytes). */
        static constexpr std::uint32_t MaxSampleBytes = 16 * 1024;
        /** Lowest accepted sample rate (Hz). */
        static constexpr std::uint32_t MinSampleRate = 8000;
        /** Highest accepted sample rate (Hz). */
        static constexpr std::uint32_t MaxSampleRate = 96000;
    };

    /** @brief What the gate learned about the one audio track it admitted. */
    struct Mp4AudioTrack {
        /** `tkhd` track_ID (every `tfhd` must name it). */
        std::uint32_t TrackId = 0;
        /** `mdhd` media timescale. */
        std::uint32_t Timescale = 0;
        /** AudioSpecificConfig sample rate (the core rate for HE-AAC). */
        std::uint32_t SampleRate = 0;
        /** AudioSpecificConfig channel configuration (1 or 2). */
        std::uint32_t Channels = 0;
        /** MPEG-4 audioObjectType: 2 (AAC-LC) or 5 (HE-AAC v1, YouTube itag 139). */
        std::uint8_t AudioObjectType = 0;
        /** True for fragmented MP4 (`mvex` + `moof`/`mdat` pairs), like every YouTube stream. */
        bool bFragmented = false;
        /** True when a `sidx` index covers the fragments (they are then validated lazily). */
        bool bIndexed = false;
    };

    /**
     * @brief A byte source that only lets a structurally sound single-track MP4/AAC file through.
     *
     * The decoder hands these bytes to Media Foundation's MPEG-4 parser in our process, and they
     * come from googlevideo or the cache: attacker-influenced input to a system parser (M6-23).
     * Open() validates the header strictly: the top-level box chain, the whole `moov` (exactly
     * one `soun` track, `mp4a` + `esds` with objectTypeIndication 0x40 and AAC-LC or HE-AAC,
     * 1–2 channels, sample tables consistent with their box sizes), and the `sidx`. Fragments a
     * `sidx` indexes are validated on first touch: a read that reaches an unvalidated fragment
     * first validates its `moof` (track, sample counts and sizes, data inside the `mdat`).
     * Any failure is sticky: every later read fails, so Media Foundation stops cleanly.
     *
     * Validating lazily keeps track start and seeks at today's cost on a range-fetched stream:
     * the gate only reads bytes Media Foundation is about to read anyway.
     *
     * @note Thread-safe (one mutex around validation state and the inner read).
     * @see docs/engine/AUDIO_PIPELINE.md "Validation gate", ADR-0142
     */
    class Mp4ValidatingSource final : public IByteSource {
    public:
        /**
         * @brief Validates Inner's header and returns the gated source.
         * @return ErrorCode::DecodeError for anything malformed, unexpected or not AAC; the
         *         message names the rule (never a URL).
         */
        static Result<std::shared_ptr<Mp4ValidatingSource>> Open(std::shared_ptr<IByteSource> Inner);

        /** @brief Reads Out.size() bytes at Offset, validating any fragment the range reaches first. */
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        /** @brief The inner source's size. */
        std::optional<std::uint64_t> Size() const override { return FileSize; }

        /** @brief The admitted audio track. */
        const Mp4AudioTrack& GetTrack() const { return Track; }

        /**
         * @brief Absolute offsets of the type fields of metadata boxes (`udta`, `meta`, `iods`,
         *        `uuid`) that we bounded but did not parse. The decoder shows them to Media
         *        Foundation as `free`, so its metadata parsers never run on them.
         */
        const std::vector<std::uint64_t>& GetHiddenTypeOffsets() const { return HiddenTypeOffsets; }

        /** @brief Releases the moov facts. */
        ~Mp4ValidatingSource() override;

        /** @brief One `sidx` reference: a fragment run validated on first touch. */
        struct Segment {
            /** Absolute offset of the first box of the segment. */
            std::uint64_t Start = 0;
            /** Absolute end (exclusive). */
            std::uint64_t End = 0;
            /** Validated already. */
            bool bValidated = false;
        };

    private:
        /** What Open() learned about the moov (sample-size defaults etc.), kept for the lazy checks. */
        struct State;

        /** Use Open(). */
        Mp4ValidatingSource(std::shared_ptr<IByteSource> InInner, std::uint64_t InFileSize);

        /** Validates every box in [Start, End) as a run of fragments (moof + mdat, plus skippable boxes). */
        Result<void> ValidateFragmentRun(std::uint64_t Start, std::uint64_t End);
        /** Makes sure [Offset, End) contains only validated bytes; caller holds Mutex. */
        Result<void> EnsureValidated(std::uint64_t Offset, std::uint64_t End);

        /** The real bytes. */
        std::shared_ptr<IByteSource> Inner;
        /** Inner's size (required: a stream of unknown size is refused). */
        std::uint64_t FileSize = 0;
        /** The admitted track. */
        Mp4AudioTrack Track;
        /** Guards the state below and serialises inner reads. */
        std::mutex Mutex;
        /** Everything before this offset was validated by Open(). */
        std::uint64_t EagerEnd = 0;
        /** `sidx` segments, sorted by Start, contiguous from EagerEnd. */
        std::vector<Segment> Segments;
        /** End of the last segment; the tail after it is walked box by box when reached. */
        std::uint64_t CoverageEnd = 0;
        /** Next unvalidated top-level offset in the tail. */
        std::uint64_t TailPos = 0;
        /** Top-level boxes validated so far (capped by Mp4Limits::MaxTopLevelBoxes). */
        std::uint64_t TopLevelBoxes = 0;
        /** Set by the first failure; every later read fails too. */
        bool bFailed = false;
        /** See GetHiddenTypeOffsets(). */
        std::vector<std::uint64_t> HiddenTypeOffsets;
        /** The moov facts (opaque here: the parser types stay in the .cpp). */
        std::unique_ptr<State> Facts;
    };

} // namespace unsignedhx
