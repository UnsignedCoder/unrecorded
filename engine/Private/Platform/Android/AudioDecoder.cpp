#include "engine/Public/Audio/AudioDecoder.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string>

#include "engine/Public/Audio/Mp4SampleReader.h"
#include "engine/Public/Audio/Mp4Validator.h"
#include "engine/Public/Core/LogCategories.h"

// Android half of CreatePlatformDecoder (ADR-0256): AndroidAacDecoder. Our MP4 validation gate,
// then our own sample reader (Mp4SampleReader, portable and unit-tested on the desktop), hand raw
// AAC frames and the esds AudioSpecificConfig to AMediaCodec ("audio/mp4a-latm"). The codec runs
// in Android's sandboxed media codec process and is updated through Mainline; AMediaExtractor
// (an in-process container parser) is never used. Output is float PCM when the codec agrees,
// 16-bit PCM converted to float otherwise, the format Player expects.

namespace unsignedhx {

namespace {
    /** The MIME type of raw (not ADTS) AAC for MediaCodec. */
    constexpr const char* AacMime = "audio/mp4a-latm";
    /** MediaFormat keys, spelled out (the NDK constants for some of them are API 28+ symbols). */
    constexpr const char* KeyCsd0 = "csd-0";
    /** @copydoc KeyCsd0 */
    constexpr const char* KeyIsAdts = "is-adts";
    /** @copydoc KeyCsd0 */
    constexpr const char* KeyPcmEncoding = "pcm-encoding";
    /** android.media.AudioFormat.ENCODING_PCM_16BIT. */
    constexpr std::int32_t PcmEncoding16Bit = 2;
    /** android.media.AudioFormat.ENCODING_PCM_FLOAT. */
    constexpr std::int32_t PcmEncodingFloat = 4;
    /** How long one dequeue may wait for output (µs). */
    constexpr std::int64_t OutputWaitUs = 10'000;
    /** Rounds with neither input taken nor output given before the codec counts as stuck (≈ 10 s). */
    constexpr int MaxIdleRounds = 1000;
    /** AAC frames overlap (MDCT): a seek starts this early and drops audio up to the target. */
    constexpr std::chrono::milliseconds SeekPreRoll{200};

    /** Media time (Timescale units) as µs, rounded; nullopt if it doesn't fit comfortably. */
    std::optional<std::int64_t> MediaToUs(const std::uint64_t Time, const std::uint32_t Timescale) {
        if (Timescale == 0) {
            return std::nullopt;
        }
        const std::uint64_t Seconds = Time / Timescale;
        if (Seconds > (1ull << 40)) {
            return std::nullopt; // 34,000 years; no real stream
        }
        const std::uint64_t Rest = Time % Timescale;
        return static_cast<std::int64_t>(Seconds * 1'000'000ull + (Rest * 1'000'000ull + Timescale / 2) / Timescale);
    }

    /** A media_status_t as text for messages. */
    std::string StatusText(const media_status_t Status) { return std::format("media_status {}", static_cast<int>(Status)); }

    /** AMediaCodec stopped and deleted together. */
    struct CodecDeleter {
        /** Stops and deletes. */
        void operator()(AMediaCodec* Codec) const {
            AMediaCodec_stop(Codec);
            AMediaCodec_delete(Codec);
        }
    };
    /** AMediaFormat deleter. */
    struct FormatDeleter {
        /** Deletes. */
        void operator()(AMediaFormat* Format) const { AMediaFormat_delete(Format); }
    };
    /** Owned codec. */
    using CodecPtr = std::unique_ptr<AMediaCodec, CodecDeleter>;
    /** Owned format. */
    using FormatPtr = std::unique_ptr<AMediaFormat, FormatDeleter>;

    /** IAudioDecoder over AMediaCodec, fed by Mp4SampleReader. */
    class AndroidAacDecoder final : public IAudioDecoder {
    public:
        /** @param InReader The sample reader (over the validation gate). @param InCodec A started decoder. */
        AndroidAacDecoder(std::unique_ptr<Mp4SampleReader> InReader, CodecPtr InCodec)
            : Reader(std::move(InReader)), Codec(std::move(InCodec)) {
            const Mp4SampleTrack& Track = Reader->GetTrack();
            PrimingUs = MediaToUs(Track.EditMediaTime, Track.Timescale).value_or(0);
            const std::uint64_t Playable = Track.Duration > Track.EditMediaTime ? Track.Duration - Track.EditMediaTime : 0;
            Duration = std::chrono::milliseconds{MediaToUs(Playable, Track.Timescale).value_or(0) / 1000};
            // The encoder delay the edit list describes is dropped like a seek to 0.
            SkipUntilUs = PrimingUs > 0 ? PrimingUs : -1;
        }

        /** Decodes until the codec has reported its output format and given one buffer, so GetFormat is final. */
        Result<void> Prime() {
            int Idle = 0;
            while (!bFormatKnown || OutputBuffers == 0) {
                if (bOutputDone) {
                    return MakeError(ErrorCode::DecodeError, "the AAC stream decoded to nothing");
                }
                bool bProgress = false;
                if (Result<std::size_t> Got = Pump(Primed, bProgress); !Got) {
                    return std::unexpected(Got.error());
                }
                Idle = bProgress ? 0 : Idle + 1;
                if (Idle > MaxIdleRounds) {
                    return MakeError(ErrorCode::Timeout, "AMediaCodec gave no output");
                }
            }
            return {};
        }

        PcmFormat GetFormat() const override { return Format; }
        std::chrono::milliseconds GetDuration() const override { return Duration; }

        Result<std::size_t> DecodeNext(std::vector<float>& Out) override {
            if (!Primed.empty()) {
                const std::size_t Frames = Primed.size() / Format.Channels;
                Out.insert(Out.end(), Primed.begin(), Primed.end());
                Primed.clear();
                return Frames;
            }
            int Idle = 0;
            while (!bOutputDone) {
                bool bProgress = false;
                Result<std::size_t> Got = Pump(Out, bProgress);
                if (!Got) {
                    return Got;
                }
                // 0 means end of stream to every caller: a buffer that lies wholly before a seek
                // target (or in the priming) is dropped and decoding goes on.
                if (*Got > 0) {
                    return Got;
                }
                Idle = bProgress ? 0 : Idle + 1;
                if (Idle > MaxIdleRounds) {
                    return MakeError(ErrorCode::Timeout, "AMediaCodec stopped producing audio");
                }
            }
            return std::size_t{0};
        }

        Result<std::chrono::milliseconds> Seek(const std::chrono::milliseconds Position) override {
            const Mp4SampleTrack& Track = Reader->GetTrack();
            const std::chrono::milliseconds Clamped = std::max(Position, std::chrono::milliseconds{0});
            // Media time = presentation time + the priming the edit list hides. The pre-roll is
            // taken from the media time, so a seek near 0 also starts at the first frame, like
            // the start of the track (the priming frames are decoded, then dropped).
            const std::uint64_t Wanted = static_cast<std::uint64_t>(Clamped.count()) * Track.Timescale / 1000 + Track.EditMediaTime;
            const std::uint64_t PreRoll = static_cast<std::uint64_t>(SeekPreRoll.count()) * Track.Timescale / 1000;
            const std::uint64_t Target = Wanted > PreRoll ? Wanted - PreRoll : 0;
            if (Result<std::uint64_t> Landed = Reader->Seek(Target); !Landed) {
                return std::unexpected(Landed.error());
            }
            if (const media_status_t Status = AMediaCodec_flush(Codec.get()); Status != AMEDIA_OK) {
                return MakeError(ErrorCode::DecodeError, "AMediaCodec_flush failed: " + StatusText(Status));
            }
            Primed.clear();
            bInputDone = false;
            bOutputDone = false;
            SkipUntilUs = static_cast<std::int64_t>(Clamped.count()) * 1000 + PrimingUs;
            return Clamped;
        }

    private:
        /**
         * One round: queue the next AAC frame if the codec has a free input buffer, then take one
         * output buffer if there is one. Appends the PCM past any pending skip to Out.
         * @param bProgress Set when the codec took input or gave anything back.
         * @return Frames appended (0 is not the end of the stream here).
         */
        Result<std::size_t> Pump(std::vector<float>& Out, bool& bProgress) {
            bool bFed = false;
            if (!bInputDone) {
                const ssize_t In = AMediaCodec_dequeueInputBuffer(Codec.get(), 0);
                if (In >= 0) {
                    if (Result<void> Fed = Feed(static_cast<std::size_t>(In)); !Fed) {
                        return std::unexpected(Fed.error());
                    }
                    bFed = true;
                    bProgress = true;
                }
            }
            AMediaCodecBufferInfo Info{};
            const ssize_t OutIndex = AMediaCodec_dequeueOutputBuffer(Codec.get(), &Info, bFed ? 0 : OutputWaitUs);
            if (OutIndex == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                return std::size_t{0};
            }
            bProgress = true;
            if (OutIndex == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                if (Result<void> Read = ReadOutputFormat(); !Read) {
                    return std::unexpected(Read.error());
                }
                return std::size_t{0};
            }
            if (OutIndex == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                return std::size_t{0};
            }
            if (OutIndex < 0) {
                return MakeError(ErrorCode::DecodeError, std::format("AMediaCodec_dequeueOutputBuffer failed ({})", static_cast<long long>(OutIndex)));
            }
            const auto Index = static_cast<std::size_t>(OutIndex);
            Result<std::size_t> Frames = TakeOutput(Index, Info, Out);
            AMediaCodec_releaseOutputBuffer(Codec.get(), Index, false);
            if (Info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
                bOutputDone = true;
            }
            return Frames;
        }

        /** Copies the next AAC frame into input buffer Index (or signals the end of the stream). */
        Result<void> Feed(const std::size_t Index) {
            Mp4Sample Sample;
            Result<bool> Got = Reader->Next(Sample, Payload);
            if (!Got) {
                // Hand the buffer back empty so the codec isn't left holding it, then fail.
                AMediaCodec_queueInputBuffer(Codec.get(), Index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                bInputDone = true;
                return std::unexpected(Got.error());
            }
            if (!*Got) {
                bInputDone = true;
                if (const media_status_t Status = AMediaCodec_queueInputBuffer(Codec.get(), Index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    Status != AMEDIA_OK) {
                    return MakeError(ErrorCode::DecodeError, "AMediaCodec_queueInputBuffer (end) failed: " + StatusText(Status));
                }
                return {};
            }
            std::size_t Capacity = 0;
            std::uint8_t* Buffer = AMediaCodec_getInputBuffer(Codec.get(), Index, &Capacity);
            if (!Buffer || Payload.size() > Capacity) {
                return MakeError(ErrorCode::DecodeError, "AAC frame larger than the codec's input buffer");
            }
            std::memcpy(Buffer, Payload.data(), Payload.size());
            const std::optional<std::int64_t> TimeUs = MediaToUs(Sample.DecodeTime, Reader->GetTrack().Timescale);
            if (!TimeUs) {
                return MakeError(ErrorCode::DecodeError, "sample time out of range");
            }
            if (const media_status_t Status = AMediaCodec_queueInputBuffer(Codec.get(), Index, 0, Payload.size(), static_cast<std::uint64_t>(*TimeUs), 0);
                Status != AMEDIA_OK) {
                return MakeError(ErrorCode::DecodeError, "AMediaCodec_queueInputBuffer failed: " + StatusText(Status));
            }
            return {};
        }

        /** Reads the codec's output format; a change after the first buffer is an error (GetFormat is fixed). */
        Result<void> ReadOutputFormat() {
            const FormatPtr Output(AMediaCodec_getOutputFormat(Codec.get()));
            if (!Output) {
                return MakeError(ErrorCode::DecodeError, "AMediaCodec has no output format");
            }
            std::int32_t Rate = 0;
            std::int32_t Channels = 0;
            std::int32_t Encoding = PcmEncoding16Bit; // the default when the key is absent
            if (!AMediaFormat_getInt32(Output.get(), AMEDIAFORMAT_KEY_SAMPLE_RATE, &Rate) ||
                !AMediaFormat_getInt32(Output.get(), AMEDIAFORMAT_KEY_CHANNEL_COUNT, &Channels)) {
                return MakeError(ErrorCode::DecodeError, "AMediaCodec output format without rate or channels");
            }
            AMediaFormat_getInt32(Output.get(), KeyPcmEncoding, &Encoding);
            if (Rate < static_cast<std::int32_t>(Mp4Limits::MinSampleRate) || Rate > 2 * static_cast<std::int32_t>(Mp4Limits::MaxSampleRate) || Channels < 1 ||
                Channels > 8 || (Encoding != PcmEncoding16Bit && Encoding != PcmEncodingFloat)) {
                return MakeError(ErrorCode::DecodeError, std::format("unsupported PCM output ({} Hz, {} ch, encoding {})", Rate, Channels, Encoding));
            }
            const PcmFormat Next{static_cast<std::uint32_t>(Rate), static_cast<std::uint32_t>(Channels)};
            if (bFormatKnown && OutputBuffers > 0 && (Next.SampleRate != Format.SampleRate || Next.Channels != Format.Channels || Encoding != OutputEncoding)) {
                return MakeError(ErrorCode::DecodeError, "the AAC stream changed format mid-track");
            }
            Format = Next;
            OutputEncoding = Encoding;
            bFormatKnown = true;
            return {};
        }

        /** Converts output buffer Index to float, drops what lies before SkipUntilUs, appends the rest. */
        Result<std::size_t> TakeOutput(const std::size_t Index, const AMediaCodecBufferInfo& Info, std::vector<float>& Out) {
            if (Info.size <= 0) {
                return std::size_t{0}; // the end-of-stream buffer is usually empty
            }
            if (!bFormatKnown) {
                if (Result<void> Read = ReadOutputFormat(); !Read) {
                    return std::unexpected(Read.error());
                }
            }
            ++OutputBuffers;
            std::size_t Capacity = 0;
            const std::uint8_t* Buffer = AMediaCodec_getOutputBuffer(Codec.get(), Index, &Capacity);
            if (!Buffer || Info.offset < 0 || static_cast<std::size_t>(Info.offset) > Capacity ||
                static_cast<std::size_t>(Info.size) > Capacity - static_cast<std::size_t>(Info.offset)) {
                return MakeError(ErrorCode::DecodeError, "AMediaCodec output buffer out of range");
            }
            const std::uint8_t* Data = Buffer + Info.offset;
            const std::size_t BytesPerSample = OutputEncoding == PcmEncodingFloat ? sizeof(float) : sizeof(std::int16_t);
            const std::size_t Frames = static_cast<std::size_t>(Info.size) / (BytesPerSample * Format.Channels);
            std::size_t Skip = 0;
            if (SkipUntilUs >= 0) {
                // Both times to whole output frames first, then the difference: rounding the
                // difference instead could land a seek one sample off (Player wants it exact).
                const auto ToFrames = [this](const std::int64_t Us) { return std::llround(static_cast<double>(Us) * Format.SampleRate / 1e6); };
                const long long Behind = ToFrames(SkipUntilUs) - ToFrames(Info.presentationTimeUs);
                if (Behind > 0) {
                    Skip = static_cast<std::size_t>(std::min<std::uint64_t>(Frames, static_cast<std::uint64_t>(Behind)));
                }
                if (Skip < Frames) {
                    SkipUntilUs = -1; // the target is inside this buffer
                }
            }
            const std::size_t First = Skip * Format.Channels;
            const std::size_t Count = Frames * Format.Channels;
            const std::size_t Base = Out.size();
            Out.resize(Base + (Count - First));
            if (OutputEncoding == PcmEncodingFloat) {
                std::memcpy(Out.data() + Base, Data + First * sizeof(float), (Count - First) * sizeof(float));
            } else {
                for (std::size_t Sample = First; Sample < Count; ++Sample) {
                    std::int16_t Value = 0;
                    std::memcpy(&Value, Data + Sample * sizeof(std::int16_t), sizeof(Value));
                    Out[Base + Sample - First] = static_cast<float>(Value) / 32768.0f;
                }
            }
            return Frames - Skip;
        }

        /** The sample reader (owns the gated source). */
        std::unique_ptr<Mp4SampleReader> Reader;
        /** The codec. */
        CodecPtr Codec;
        /** Output format (fixed after Prime()). */
        PcmFormat Format;
        /** ENCODING_PCM_FLOAT or ENCODING_PCM_16BIT. */
        std::int32_t OutputEncoding = PcmEncoding16Bit;
        /** Output format read. */
        bool bFormatKnown = false;
        /** Non-empty output buffers seen. */
        std::uint64_t OutputBuffers = 0;
        /** Track duration without the priming. */
        std::chrono::milliseconds Duration{0};
        /** The edit list's priming in µs of media time. */
        std::int64_t PrimingUs = 0;
        /** Audio before this media time (µs) is dropped; -1 = nothing to drop. */
        std::int64_t SkipUntilUs = -1;
        /** PCM decoded by Prime(), handed out by the first DecodeNext. */
        std::vector<float> Primed;
        /** Reused frame buffer. */
        std::vector<std::uint8_t> Payload;
        /** End of stream queued to the codec. */
        bool bInputDone = false;
        /** End of stream came out of the codec. */
        bool bOutputDone = false;
    };

    /** The codec's name for the log, e.g. "c2.android.aac.decoder". */
    std::string CodecName(AMediaCodec* Codec) {
        char* Name = nullptr;
        if (AMediaCodec_getName(Codec, &Name) != AMEDIA_OK || !Name) {
            return "unknown";
        }
        std::string Out(Name);
        AMediaCodec_releaseName(Codec, Name);
        return Out;
    }
} // namespace

Result<std::unique_ptr<IAudioDecoder>> CreatePlatformDecoder(std::shared_ptr<IByteSource> Source) {
    // Our bounds-checked validation first (M6-23), then our own reader: no platform parser
    // touches the container, and the codec only ever sees single AAC frames.
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(std::move(Source));
    if (!Gate) {
        return std::unexpected(Gate.error());
    }
    Result<std::unique_ptr<Mp4SampleReader>> Reader = Mp4SampleReader::Open(*Gate);
    if (!Reader) {
        return std::unexpected(Reader.error());
    }
    const Mp4SampleTrack& Track = (*Reader)->GetTrack();

    CodecPtr Codec(AMediaCodec_createDecoderByType(AacMime));
    if (!Codec) {
        return MakeError(ErrorCode::DecodeError, "no AAC decoder on this device");
    }
    const FormatPtr Input(AMediaFormat_new());
    AMediaFormat_setString(Input.get(), AMEDIAFORMAT_KEY_MIME, AacMime);
    AMediaFormat_setInt32(Input.get(), AMEDIAFORMAT_KEY_SAMPLE_RATE, static_cast<std::int32_t>(Track.SampleRate));
    AMediaFormat_setInt32(Input.get(), AMEDIAFORMAT_KEY_CHANNEL_COUNT, static_cast<std::int32_t>(Track.Channels));
    AMediaFormat_setInt32(Input.get(), KeyIsAdts, 0);
    AMediaFormat_setInt32(Input.get(), KeyPcmEncoding, PcmEncodingFloat); // a request; 16-bit is converted
    AMediaFormat_setBuffer(Input.get(), KeyCsd0, Track.AudioSpecificConfig.data(), Track.AudioSpecificConfig.size());
    if (const media_status_t Status = AMediaCodec_configure(Codec.get(), Input.get(), nullptr, nullptr, 0); Status != AMEDIA_OK) {
        return MakeError(ErrorCode::DecodeError, "AMediaCodec_configure failed: " + StatusText(Status));
    }
    if (const media_status_t Status = AMediaCodec_start(Codec.get()); Status != AMEDIA_OK) {
        return MakeError(ErrorCode::DecodeError, "AMediaCodec_start failed: " + StatusText(Status));
    }
    const std::string Name = CodecName(Codec.get());

    auto Decoder = std::make_unique<AndroidAacDecoder>(std::move(*Reader), std::move(Codec));
    if (Result<void> Primed = Decoder->Prime(); !Primed) {
        YTM_LOG(LogAudio, Warning, "AAC decoder {} failed on the first frames: {}", Name, Primed.error().ToString());
        return std::unexpected(Primed.error());
    }
    YTM_LOG(LogAudio, Info, "AAC decoder {}: {} Hz, {} ch", Name, Decoder->GetFormat().SampleRate, Decoder->GetFormat().Channels);
    return std::unique_ptr<IAudioDecoder>(std::move(Decoder));
}

} // namespace unsignedhx
