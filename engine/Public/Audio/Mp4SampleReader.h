#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /**
     * @brief Limits the sample reader adds on top of Mp4Limits (it reads every one of them too).
     *
     * They bound what one hostile header can make the reader allocate: the sample list of one
     * fragment, or of a whole non-fragmented file, lives in memory.
     */
    struct Mp4ReaderLimits {
        /** Samples in one fragment (a YouTube fragment holds about 430; 65,536 is 25 minutes at 44.1 kHz). */
        static constexpr std::uint32_t MaxSamplesPerFragment = 1u << 16;
        /** Samples in a non-fragmented file (3.4 hours of AAC-LC at 44.1 kHz; 12 MB of index at most). */
        static constexpr std::uint32_t MaxSamplesInMoov = 1u << 19;
        /** Largest AudioSpecificConfig kept (AAC-LC needs 2 bytes, HE-AAC with explicit SBR 5). */
        static constexpr std::size_t MaxAudioSpecificConfigBytes = 64;
        /** Media times above this are refused, so sums of times and durations can't overflow. */
        static constexpr std::uint64_t MaxMediaTime = 1ull << 62;
    };

    /** @brief The one AAC track the reader found, with what a codec needs to decode it. */
    struct Mp4SampleTrack {
        /** `tkhd` track_ID (every fragment must name it). */
        std::uint32_t TrackId = 0;
        /** `mdhd` media timescale: the unit of every sample time and duration. */
        std::uint32_t Timescale = 0;
        /** AudioSpecificConfig sample rate (the core rate for HE-AAC). */
        std::uint32_t SampleRate = 0;
        /** AudioSpecificConfig channel configuration (1 or 2). */
        std::uint32_t Channels = 0;
        /** MPEG-4 audioObjectType: 2 (AAC-LC) or 5 (HE-AAC v1). */
        std::uint8_t AudioObjectType = 0;
        /** The AudioSpecificConfig bytes from `esds` (the codec's csd-0). */
        std::vector<std::uint8_t> AudioSpecificConfig;
        /** Media duration in Timescale units (sample tables, `sidx`, `mehd` or `mdhd`); 0 if unknown. */
        std::uint64_t Duration = 0;
        /** Leading samples to drop (the encoder delay), from the first `elst` entry; 0 if none. */
        std::uint64_t EditMediaTime = 0;
        /** True for fragmented MP4 (`mvex`, then `moof`/`mdat` pairs), like every YouTube stream. */
        bool bFragmented = false;
        /** True when a `sidx` indexes the fragments (seeks jump straight to the right one). */
        bool bIndexed = false;
    };

    /** @brief One coded AAC frame: where it is and when it plays. */
    struct Mp4Sample {
        /** Absolute file offset of its first byte. */
        std::uint64_t Offset = 0;
        /** Its size in bytes (1 to Mp4Limits::MaxSampleBytes). */
        std::uint32_t Size = 0;
        /** Decode time in Mp4SampleTrack::Timescale units. */
        std::uint64_t DecodeTime = 0;
        /** Duration in Timescale units (never 0). */
        std::uint32_t Duration = 0;
    };

    /**
     * @brief Reads the AAC frames out of an MP4 file: our own container parser, so no platform
     *        demuxer ever sees stream bytes (ADR-0256).
     *
     * Covers the subset Mp4ValidatingSource accepts: one `soun` track with `mp4a`/`esds`
     * (AAC-LC or HE-AAC v1, mono or stereo), either fragmented (`moov` with `mvex`, an optional
     * `sidx`, then `moof`/`mdat` pairs read one fragment at a time) or with the samples in the
     * `moov`'s sample tables. Seeks go through the `sidx` when there is one, else a forward walk
     * over the fragment headers (payloads are never read for a seek).
     *
     * The input is untrusted network data. The reader stands on its own, without the validation
     * gate in front of it: every box length is checked against its parent and the file, the box
     * nesting is fixed by the code (no recursion on box contents), header boxes are read whole
     * only below Mp4Limits caps, tables and sample counts are capped (Mp4ReaderLimits), every
     * sample must lie inside its `mdat`, and all arithmetic on sizes and times is checked. A
     * malformed file is ErrorCode::DecodeError, never a crash, an unbounded allocation or an
     * endless loop. Platform-neutral C++: its tests run on the desktop.
     *
     * @note Not thread-safe: owned by one decoder on the decode thread.
     * @see engine/Private/Platform/Android/AudioDecoder.cpp, docs/engine/AUDIO_PIPELINE.md
     */
    class Mp4SampleReader {
    public:
        /**
         * @brief Parses the header (`ftyp`, `moov`, `sidx`) of Source.
         * @param Source The MP4 bytes; its Size() must be known. Usually an Mp4ValidatingSource.
         * @return The reader, positioned at the first sample; DecodeError if the file isn't the
         *         MP4/AAC subset above or is malformed.
         */
        static Result<std::unique_ptr<Mp4SampleReader>> Open(std::shared_ptr<IByteSource> Source);

        /** @brief Frees the reader. */
        ~Mp4SampleReader();
        Mp4SampleReader(const Mp4SampleReader&) = delete;
        Mp4SampleReader& operator=(const Mp4SampleReader&) = delete;

        /** @brief The track found by Open(). */
        const Mp4SampleTrack& GetTrack() const;

        /**
         * @brief Reads the next sample.
         * @param Sample Receives its position and timing.
         * @param Payload Receives its bytes (resized to Sample.Size).
         * @return true with a sample, false at the end of the stream, or an error (DecodeError for
         *         a malformed fragment, the source's error for a failed read). After an error the
         *         reader stays failed until the next successful Seek().
         */
        Result<bool> Next(Mp4Sample& Sample, std::vector<std::uint8_t>& Payload);

        /**
         * @brief Positions the reader so Next() returns the sample that plays at MediaTime.
         * @param MediaTime Target in Timescale units.
         * @return The decode time of that sample (at or before MediaTime); past the end, the
         *         reader is at the end and the result is the end time.
         */
        Result<std::uint64_t> Seek(std::uint64_t MediaTime);

    private:
        /** Parser state (fragment list, sample tables), kept out of the header. */
        struct State;

        /** Use Open(). */
        explicit Mp4SampleReader(std::unique_ptr<State> InState);

        /** The state. */
        std::unique_ptr<State> S;
    };

} // namespace unsignedhx
