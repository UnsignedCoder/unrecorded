#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Interleaved floating-point PCM audio with its format.
     *
     * The common currency of the drift meter: WAV files and loopback captures both end up
     * here before analysis. Samples are nominally in [-1, 1].
     */
    struct PcmAudio {
        /** Interleaved samples, Channels per frame. */
        std::vector<float> Interleaved;
        /** Frames per second. */
        std::uint32_t SampleRate = 0;
        /** Channels per frame (>= 1 when valid). */
        std::uint16_t Channels = 0;

        /** @brief Number of whole frames held. */
        std::size_t GetFrameCount() const { return Channels == 0 ? 0 : Interleaved.size() / Channels; }
    };

    /** @brief Sample encoding used when writing a WAV file. */
    enum class WavSampleFormat : std::uint8_t {
        /** 16-bit signed integer PCM (WAVE_FORMAT_PCM), clipped to [-1, 1]. */
        Pcm16,
        /** 32-bit IEEE float (WAVE_FORMAT_IEEE_FLOAT). */
        Float32,
    };

    /**
     * @brief Minimal RIFF/WAVE reader and writer for the drift meter.
     *
     * Reads 16-bit, 24-bit and 32-bit integer PCM, 32-bit float and 64-bit float, either as
     * plain WAVE_FORMAT_PCM / WAVE_FORMAT_IEEE_FLOAT or wrapped in WAVE_FORMAT_EXTENSIBLE.
     * Unknown chunks (LIST, fact, ...) are skipped, honouring the RIFF pad byte. A data
     * chunk whose declared size runs past the end of the file is truncated to what is
     * there, since recorders that are killed mid-write leave exactly that.
     *
     * @note Input files are untrusted: every size is bounds-checked before use.
     */
    class WavFile {
    public:
        /**
         * @brief Parses an in-memory WAV image.
         * @param Bytes The whole file.
         * @return The decoded audio, or ParseError describing the first problem found.
         */
        static Result<PcmAudio> Parse(std::span<const std::uint8_t> Bytes);

        /**
         * @brief Reads and parses a WAV file from disk.
         * @param Path File to read.
         * @return The decoded audio, IoError when the file can't be read, or ParseError.
         */
        static Result<PcmAudio> Read(const std::filesystem::path& Path);

        /**
         * @brief Encodes audio as a WAV image.
         * @param Audio Audio to encode (Channels and SampleRate must be non-zero).
         * @param Format Sample encoding.
         * @return The file bytes, or InvalidArgument for an empty format.
         */
        static Result<std::vector<std::uint8_t>> Encode(const PcmAudio& Audio, WavSampleFormat Format);

        /**
         * @brief Encodes and writes audio to a WAV file, replacing any existing file.
         * @param Path Destination.
         * @param Audio Audio to write.
         * @param Format Sample encoding.
         * @return Nothing on success, InvalidArgument or IoError otherwise.
         */
        static Result<void> Write(const std::filesystem::path& Path, const PcmAudio& Audio, WavSampleFormat Format);
    };
} // namespace unsignedhx
