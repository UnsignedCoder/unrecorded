#include "tools/drift-meter/Analysis/WavFile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <string>

namespace unsignedhx {
    namespace {
        /** WAVE_FORMAT_PCM. */
        constexpr std::uint16_t FormatTagPcm = 0x0001;
        /** WAVE_FORMAT_IEEE_FLOAT. */
        constexpr std::uint16_t FormatTagFloat = 0x0003;
        /** WAVE_FORMAT_EXTENSIBLE: the real tag is the first two bytes of the SubFormat GUID. */
        constexpr std::uint16_t FormatTagExtensible = 0xFFFE;
        /** Refuse files above 1 GiB: an hour of 48 kHz stereo float is ~1.4 GB, far beyond a drift run. */
        constexpr std::uintmax_t MaxFileBytes = std::uintmax_t{1} << 30U;
        /** Upper bound on channels we accept (anything larger is a corrupt header). */
        constexpr std::uint16_t MaxChannels = 32;

        /** @brief Little-endian 16-bit read; the caller guarantees Offset + 2 <= size. */
        std::uint16_t ReadU16(const std::span<const std::uint8_t> Bytes, const std::size_t Offset) {
            return static_cast<std::uint16_t>(Bytes[Offset] | (Bytes[Offset + 1] << 8U));
        }

        /** @brief Little-endian 32-bit read; the caller guarantees Offset + 4 <= size. */
        std::uint32_t ReadU32(const std::span<const std::uint8_t> Bytes, const std::size_t Offset) {
            return static_cast<std::uint32_t>(Bytes[Offset]) | (static_cast<std::uint32_t>(Bytes[Offset + 1]) << 8U) |
                   (static_cast<std::uint32_t>(Bytes[Offset + 2]) << 16U) | (static_cast<std::uint32_t>(Bytes[Offset + 3]) << 24U);
        }

        /** @brief Appends a little-endian 16-bit value. */
        void PutU16(std::vector<std::uint8_t>& Out, const std::uint16_t Value) {
            Out.push_back(static_cast<std::uint8_t>(Value & 0xFFU));
            Out.push_back(static_cast<std::uint8_t>((Value >> 8U) & 0xFFU));
        }

        /** @brief Appends a little-endian 32-bit value. */
        void PutU32(std::vector<std::uint8_t>& Out, const std::uint32_t Value) {
            for (unsigned Shift = 0; Shift < 32; Shift += 8) {
                Out.push_back(static_cast<std::uint8_t>((Value >> Shift) & 0xFFU));
            }
        }

        /** @brief UTF-8 form of a path for messages (path::string() can throw on characters outside the ANSI code page). */
        std::string PathText(const std::filesystem::path& Path) {
            const std::u8string Utf8 = Path.u8string();
            return {reinterpret_cast<const char*>(Utf8.data()), Utf8.size()};
        }

        /** @brief Four-character chunk id comparison. */
        bool IsTag(const std::span<const std::uint8_t> Bytes, const std::size_t Offset, const char* Tag) {
            return std::memcmp(Bytes.data() + Offset, Tag, 4) == 0;
        }
    } // namespace

    Result<PcmAudio> WavFile::Parse(const std::span<const std::uint8_t> Bytes) {
        if (Bytes.size() < 12 || !IsTag(Bytes, 0, "RIFF") || !IsTag(Bytes, 8, "WAVE")) {
            return MakeError(ErrorCode::ParseError, "not a RIFF/WAVE file");
        }

        bool bHaveFormat = false;
        std::uint16_t FormatTag = 0;
        std::uint16_t Channels = 0;
        std::uint32_t SampleRate = 0;
        std::uint16_t BlockAlign = 0;
        std::uint16_t BitsPerSample = 0;
        std::span<const std::uint8_t> Data;
        bool bHaveData = false;

        std::size_t Offset = 12;
        while (Offset + 8 <= Bytes.size()) {
            const std::uint32_t ChunkSize = ReadU32(Bytes, Offset + 4);
            const std::size_t BodyStart = Offset + 8;
            const std::size_t Available = Bytes.size() - BodyStart;
            const std::size_t BodySize = std::min<std::size_t>(ChunkSize, Available);

            if (IsTag(Bytes, Offset, "fmt ")) {
                if (BodySize < 16) {
                    return MakeError(ErrorCode::ParseError, "fmt chunk too short");
                }
                FormatTag = ReadU16(Bytes, BodyStart);
                Channels = ReadU16(Bytes, BodyStart + 2);
                SampleRate = ReadU32(Bytes, BodyStart + 4);
                BlockAlign = ReadU16(Bytes, BodyStart + 12);
                BitsPerSample = ReadU16(Bytes, BodyStart + 14);
                if (FormatTag == FormatTagExtensible) {
                    // cbSize(2) validBits(2) channelMask(4) SubFormat GUID(16): the GUID starts at +24.
                    if (BodySize < 40) {
                        return MakeError(ErrorCode::ParseError, "WAVE_FORMAT_EXTENSIBLE fmt chunk too short");
                    }
                    FormatTag = ReadU16(Bytes, BodyStart + 24);
                }
                bHaveFormat = true;
            } else if (IsTag(Bytes, Offset, "data")) {
                Data = Bytes.subspan(BodyStart, BodySize);
                bHaveData = true;
                break;
            }

            // Chunks are word aligned: an odd-sized body is followed by one pad byte.
            const std::size_t Advance = 8 + static_cast<std::size_t>(ChunkSize) + (ChunkSize & 1U);
            if (Advance > Bytes.size() - Offset) {
                break;
            }
            Offset += Advance;
        }

        if (!bHaveFormat) {
            return MakeError(ErrorCode::ParseError, "missing fmt chunk");
        }
        if (!bHaveData) {
            return MakeError(ErrorCode::ParseError, "missing data chunk");
        }
        if (Channels == 0 || Channels > MaxChannels) {
            return MakeError(ErrorCode::ParseError, std::format("unsupported channel count {}", Channels));
        }
        if (SampleRate < 1000 || SampleRate > 768000) {
            return MakeError(ErrorCode::ParseError, std::format("unsupported sample rate {}", SampleRate));
        }

        const bool bInteger = FormatTag == FormatTagPcm && (BitsPerSample == 16 || BitsPerSample == 24 || BitsPerSample == 32);
        const bool bFloat = FormatTag == FormatTagFloat && (BitsPerSample == 32 || BitsPerSample == 64);
        if (!bInteger && !bFloat) {
            return MakeError(ErrorCode::ParseError, std::format("unsupported sample format (tag {:#x}, {} bits)", FormatTag, BitsPerSample));
        }
        const std::size_t BytesPerSample = BitsPerSample / 8U;
        if (BlockAlign != BytesPerSample * Channels) {
            return MakeError(ErrorCode::ParseError, "block align does not match channels x sample size");
        }

        PcmAudio Audio;
        Audio.SampleRate = SampleRate;
        Audio.Channels = Channels;
        const std::size_t FrameCount = Data.size() / BlockAlign;
        const std::size_t SampleCount = FrameCount * Channels;
        Audio.Interleaved.resize(SampleCount);
        for (std::size_t I = 0; I < SampleCount; ++I) {
            const std::size_t At = I * BytesPerSample;
            float Value = 0.0F;
            if (bFloat && BitsPerSample == 32) {
                const std::uint32_t Raw = ReadU32(Data, At);
                std::memcpy(&Value, &Raw, sizeof(Value));
            } else if (bFloat) {
                const std::uint64_t Raw = static_cast<std::uint64_t>(ReadU32(Data, At)) | (static_cast<std::uint64_t>(ReadU32(Data, At + 4)) << 32U);
                double Wide = 0.0;
                std::memcpy(&Wide, &Raw, sizeof(Wide));
                Value = static_cast<float>(Wide);
            } else if (BitsPerSample == 16) {
                Value = static_cast<float>(static_cast<std::int16_t>(ReadU16(Data, At))) / 32768.0F;
            } else if (BitsPerSample == 24) {
                const std::uint32_t Raw = static_cast<std::uint32_t>(Data[At]) | (static_cast<std::uint32_t>(Data[At + 1]) << 8U) |
                                          (static_cast<std::uint32_t>(Data[At + 2]) << 16U);
                // Sign-extend from bit 23 by shifting the value into the top of an int32.
                const std::int32_t Signed = static_cast<std::int32_t>(Raw << 8U) / 256;
                Value = static_cast<float>(Signed) / 8388608.0F;
            } else {
                Value = static_cast<float>(static_cast<double>(static_cast<std::int32_t>(ReadU32(Data, At))) / 2147483648.0);
            }
            // NaN/inf in a float file would poison every correlation; treat them as silence.
            Audio.Interleaved[I] = std::isfinite(Value) ? Value : 0.0F;
        }
        return Audio;
    }

    Result<PcmAudio> WavFile::Read(const std::filesystem::path& Path) {
        std::error_code Ec;
        const std::uintmax_t Size = std::filesystem::file_size(Path, Ec);
        if (Ec) {
            return MakeError(ErrorCode::IoError, std::format("cannot stat {}: {}", PathText(Path), Ec.message()));
        }
        if (Size > MaxFileBytes) {
            return MakeError(ErrorCode::InvalidArgument, std::format("{} is larger than 1 GiB", PathText(Path)));
        }
        std::ifstream Stream(Path, std::ios::binary);
        if (!Stream) {
            return MakeError(ErrorCode::IoError, std::format("cannot open {}", PathText(Path)));
        }
        std::vector<std::uint8_t> Bytes(static_cast<std::size_t>(Size));
        Stream.read(reinterpret_cast<char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        if (Stream.gcount() != static_cast<std::streamsize>(Bytes.size())) {
            return MakeError(ErrorCode::IoError, std::format("short read on {}", PathText(Path)));
        }
        return Parse(Bytes);
    }

    Result<std::vector<std::uint8_t>> WavFile::Encode(const PcmAudio& Audio, const WavSampleFormat Format) {
        if (Audio.Channels == 0 || Audio.SampleRate == 0) {
            return MakeError(ErrorCode::InvalidArgument, "audio has no channels or sample rate");
        }

        std::uint16_t FormatTag = FormatTagPcm;
        std::uint16_t BitsPerSample = 16;
        switch (Format) {
            case WavSampleFormat::Pcm16:
                FormatTag = FormatTagPcm;
                BitsPerSample = 16;
                break;
            case WavSampleFormat::Float32:
                FormatTag = FormatTagFloat;
                BitsPerSample = 32;
                break;
        }
        const std::uint16_t BlockAlign = static_cast<std::uint16_t>(Audio.Channels * (BitsPerSample / 8U));
        const std::size_t FrameCount = Audio.GetFrameCount();
        const std::size_t DataBytes = FrameCount * BlockAlign;
        if (DataBytes > 0xFFFFFFFFULL - 44) {
            return MakeError(ErrorCode::InvalidArgument, "audio too long for a RIFF file");
        }

        std::vector<std::uint8_t> Out;
        Out.reserve(44 + DataBytes);
        Out.insert(Out.end(), {'R', 'I', 'F', 'F'});
        PutU32(Out, static_cast<std::uint32_t>(36 + DataBytes));
        Out.insert(Out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
        PutU32(Out, 16);
        PutU16(Out, FormatTag);
        PutU16(Out, Audio.Channels);
        PutU32(Out, Audio.SampleRate);
        PutU32(Out, Audio.SampleRate * BlockAlign);
        PutU16(Out, BlockAlign);
        PutU16(Out, BitsPerSample);
        Out.insert(Out.end(), {'d', 'a', 't', 'a'});
        PutU32(Out, static_cast<std::uint32_t>(DataBytes));

        const std::size_t SampleCount = FrameCount * Audio.Channels;
        for (std::size_t I = 0; I < SampleCount; ++I) {
            const float Value = Audio.Interleaved[I];
            switch (Format) {
                case WavSampleFormat::Pcm16: {
                    // The same 1/32768 step Parse divides by, so a decoded file writes back
                    // bit-identical (scaling by 32767 shrank every sample on each round trip).
                    // +1.0 has no 16-bit code and clips to 32767; a NaN is written as silence.
                    const float Finite = std::isfinite(Value) ? Value : 0.0F;
                    const long Scaled = std::clamp(std::lround(static_cast<double>(std::clamp(Finite, -1.0F, 1.0F)) * 32768.0), -32768L, 32767L);
                    PutU16(Out, static_cast<std::uint16_t>(static_cast<std::int16_t>(Scaled)));
                    break;
                }
                case WavSampleFormat::Float32: {
                    std::uint32_t Raw = 0;
                    std::memcpy(&Raw, &Value, sizeof(Raw));
                    PutU32(Out, Raw);
                    break;
                }
            }
        }
        return Out;
    }

    Result<void> WavFile::Write(const std::filesystem::path& Path, const PcmAudio& Audio, const WavSampleFormat Format) {
        auto Bytes = Encode(Audio, Format);
        if (!Bytes) {
            return std::unexpected(Bytes.error());
        }
        std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
        if (!Stream) {
            return MakeError(ErrorCode::IoError, std::format("cannot create {}", PathText(Path)));
        }
        Stream.write(reinterpret_cast<const char*>(Bytes->data()), static_cast<std::streamsize>(Bytes->size()));
        if (!Stream) {
            return MakeError(ErrorCode::IoError, std::format("write failed on {}", PathText(Path)));
        }
        return {};
    }
} // namespace unsignedhx
