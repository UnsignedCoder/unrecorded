#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Interleaved float PCM format. */
    struct PcmFormat {
        std::uint32_t SampleRate = 0;
        std::uint32_t Channels = 0;
    };

    /**
     * @brief Compressed audio → interleaved float32 PCM.
     *
     * One instance per track. Not thread-safe: owned and driven by the player's decode thread.
     *
     * @see CreatePlatformDecoder (ADR-0014)
     */
    class IAudioDecoder {
    public:
        virtual ~IAudioDecoder() = default;

        /** @brief Output format (fixed for the life of the decoder). */
        virtual PcmFormat GetFormat() const = 0;

        /** @brief Total duration if known (from the container). */
        virtual std::chrono::milliseconds GetDuration() const = 0;

        /**
         * @brief Decodes the next chunk and appends interleaved samples to Out.
         * @return Frames appended; 0 at end of stream.
         */
        virtual Result<std::size_t> DecodeNext(std::vector<float>& Out) = 0;

        /**
         * @brief Seeks so the next DecodeNext starts at (or just before) Position.
         * @return The actual start position of the next decoded chunk.
         * @note AAC seeks land on a frame boundary (≈23ms granularity at 44.1k). The decoder
         *       drops the leading samples itself, so the next chunk starts at Position.
         */
        virtual Result<std::chrono::milliseconds> Seek(std::chrono::milliseconds Position) = 0;
    };

    /**
     * @brief Creates the platform's MP4/AAC decoder (YouTube Music itags 140/141), ADR-0251.
     *
     * Windows: Media Foundation, reading compressed bytes from Source through an IStream
     * adapter, so the same decoder works over files, HTTP ranges and the encrypted cache
     * (Private/Platform/Win/MfDecoder.cpp). Android: Mp4SampleReader (our own MP4 parser, behind
     * the same validation gate) feeding AMediaCodec, ADR-0256
     * (Private/Platform/Android/AudioDecoder.cpp). Other POSIX: fails with DecodeError.
     * @param Source Bytes of an MP4/M4A container (shared; the decoder keeps it alive).
     */
    Result<std::unique_ptr<IAudioDecoder>> CreatePlatformDecoder(std::shared_ptr<IByteSource> Source);
} // namespace unsignedhx
