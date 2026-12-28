#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"

namespace unsignedhx {

    /**
     * @brief The audio track's edit list in an MP4 header, which says how many leading samples
     *        to skip (the AAC encoder delay, "priming").
     *
     * YouTube Music's art tracks are fragmented MP4 with an edit list (media_time 1600 of
     * 44100). Windows Media Foundation's MP4 parser returns no samples at all for such files, so
     * every album track "ended" on its first read (2026-11-26). The decoder hides the edit list
     * from Media Foundation (EditListMaskSource) and drops the priming samples itself.
     *
     * @note The input comes from the network: every size is bounds-checked, nesting is fixed,
     *       and the header read is capped (MaxMoovBytes).
     * @see engine/Private/Platform/Win/MfDecoder.cpp, docs/engine/AUDIO_PIPELINE.md
     */
    struct Mp4EditList {
        /** Absolute file offset of the `edts` box's 4-byte type field (what gets masked). */
        std::uint64_t EdtsTypeOffset = 0;
        /** Samples to skip at the start, in the track's media timescale (`elst` media_time). */
        std::uint64_t MediaTime = 0;
        /** The track's media timescale (`mdhd`), e.g. 44100. */
        std::uint32_t Timescale = 0;

        /** Largest `moov` we read while looking for the edit list. */
        static constexpr std::uint64_t MaxMoovBytes = 4ull * 1024 * 1024;

        /**
         * @brief Finds the first audio track's edit list.
         * @return The edit list if the file has one with a positive media_time and a known
         *         timescale; nullopt otherwise (no moov in the first boxes, no edts, an empty
         *         or malformed edit list). Never fails: a file we can't read is left alone.
         */
        static std::optional<Mp4EditList> Find(IByteSource& Source);

        /**
         * @brief The priming as Media Foundation time (100 ns units), rounded to the nearest unit.
         *        Truncating here and again in FramesIn100ns kept one priming sample (1600 of
         *        44100 came back as 1599 frames).
         */
        std::int64_t Priming100ns() const;

        /**
         * @brief The number of frames in a span of 100 ns units at SampleRate, rounded to the
         *        nearest frame (a 100 ns time is already rounded, so truncating can lose a frame).
         * @return 0 for a span of 0 or less, or a SampleRate of 0.
         */
        static std::uint64_t FramesIn100ns(std::int64_t Span100ns, std::uint32_t SampleRate);
    };

    /**
     * @brief A byte source that shows chosen boxes as `free` (a box every parser skips): the
     *        `edts`, so Media Foundation ignores the edit list, and the metadata boxes the
     *        validation gate bounded but did not parse (Mp4ValidatingSource::GetHiddenTypeOffsets).
     *        All other bytes pass through unchanged.
     */
    class EditListMaskSource final : public IByteSource {
    public:
        /**
         * @param InInner The real source.
         * @param InEdtsTypeOffset Offset of the `edts` type field (Mp4EditList::EdtsTypeOffset).
         */
        EditListMaskSource(std::shared_ptr<IByteSource> InInner, std::uint64_t InEdtsTypeOffset);

        /**
         * @param InInner The real source.
         * @param InTypeOffsets Offsets of every box type field to show as `free`.
         */
        EditListMaskSource(std::shared_ptr<IByteSource> InInner, std::vector<std::uint64_t> InTypeOffsets);

        /** @brief Reads from the inner source, replacing the masked type bytes that are in range. */
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override;
        /** @brief The inner source's size. */
        std::optional<std::uint64_t> Size() const override;

    private:
        /** The wrapped source. */
        std::shared_ptr<IByteSource> Inner;
        /** Where each masked type field starts. */
        std::vector<std::uint64_t> TypeOffsets;
    };

} // namespace unsignedhx
