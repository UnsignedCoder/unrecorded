// 14.1.5: Mp4SampleReader, our own fMP4/MP4 sample reader in front of AMediaCodec (ADR-0256).
// Portable: every file is built in memory by Mp4TestFile.h, so these run on every platform.
// The reader handles untrusted network bytes, so most of this suite is malformed input:
// hand-made breakages first, then a deterministic mutation loop over several valid files.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "engine/Public/Audio/Mp4SampleReader.h"
#include "engine/Public/Audio/Mp4Validator.h"
#include "Mp4TestFile.h"

using namespace unsignedhx;
using namespace unsignedhx::Testing::Mp4;

namespace {
    constexpr std::uint32_t Frame = 1024; // samples per AAC frame, the builder's sample duration

    /** Records every read, to prove what a seek touches. */
    class RecordingSource final : public IByteSource {
    public:
        explicit RecordingSource(ByteVec In) : Inner(std::move(In)) {}
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override {
            Reads.emplace_back(Offset, Offset + Out.size());
            return Inner.ReadAt(Offset, Out);
        }
        std::optional<std::uint64_t> Size() const override { return Inner.Size(); }
        MemorySource Inner;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> Reads;
    };

    /** Claims more bytes than it has (a source that shrank, or lies). */
    class ShortSource final : public IByteSource {
    public:
        ShortSource(ByteVec In, std::uint64_t Claimed) : Inner(std::move(In)), ClaimedSize(Claimed) {}
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override { return Inner.ReadAt(Offset, Out); }
        std::optional<std::uint64_t> Size() const override { return ClaimedSize; }
        MemorySource Inner;
        std::uint64_t ClaimedSize;
    };

    /** What reading a whole file gave. */
    struct Drained {
        /** Open() or the first failing call's error; empty when the file read to its end. */
        std::optional<ErrorCode> Code;
        /** The error text, for failure messages. */
        std::string Message;
        /** Payloads in order. */
        std::vector<ByteVec> Payloads;
        /** Samples in order. */
        std::vector<Mp4Sample> Samples;
    };

    /**
     * Opens Source and reads every sample, checking the invariants that hold for any input:
     * each sample lies inside the file, its payload has its size, its duration isn't 0, and the
     * walk ends. Fails the test on a violated invariant.
     */
    Drained Drain(const std::shared_ptr<IByteSource>& Source) {
        Drained Out;
        Result<std::unique_ptr<Mp4SampleReader>> Reader = Mp4SampleReader::Open(Source);
        if (!Reader) {
            Out.Code = Reader.error().Code;
            Out.Message = Reader.error().ToString();
            return Out;
        }
        const std::uint64_t FileSize = Source->Size().value_or(0);
        Mp4Sample Sample;
        ByteVec Payload;
        // Every sample takes at least one byte of the file, so more samples than bytes is a loop.
        for (std::uint64_t Guard = 0; Guard <= FileSize; ++Guard) {
            Result<bool> Got = (*Reader)->Next(Sample, Payload);
            if (!Got) {
                Out.Code = Got.error().Code;
                Out.Message = Got.error().ToString();
                return Out;
            }
            if (!*Got) {
                return Out;
            }
            EXPECT_GE(Sample.Size, 1u);
            EXPECT_LE(Sample.Size, Mp4Limits::MaxSampleBytes);
            EXPECT_LE(Sample.Offset + Sample.Size, FileSize);
            EXPECT_EQ(Payload.size(), Sample.Size);
            EXPECT_GT(Sample.Duration, 0u);
            Out.Samples.push_back(Sample);
            Out.Payloads.push_back(Payload);
        }
        ADD_FAILURE() << "the reader handed out more samples than the file has bytes";
        return Out;
    }

    Drained Drain(ByteVec Bytes) { return Drain(Memory(std::move(Bytes))); }

    /** Asserts the file is refused (at Open or while reading) with a DecodeError, never a crash. */
    void ExpectMalformed(ByteVec Bytes, const char* Why) {
        const Drained D = Drain(std::move(Bytes));
        EXPECT_EQ(D.Code, ErrorCode::DecodeError) << Why << ": " << (!D.Code ? "read to the end" : D.Message);
    }

    /** Opens Bytes, or fails the test. */
    std::unique_ptr<Mp4SampleReader> OpenOk(ByteVec Bytes) {
        Result<std::unique_ptr<Mp4SampleReader>> Reader = Mp4SampleReader::Open(Memory(std::move(Bytes)));
        EXPECT_TRUE(Reader) << Reader.error().ToString();
        return Reader ? std::move(*Reader) : nullptr;
    }

    /** Frames of varied sizes and contents, so a wrong offset shows. */
    std::vector<ByteVec> VariedFrames(int Count) {
        std::vector<ByteVec> Frames;
        for (int I = 0; I < Count; ++I) {
            ByteVec F(static_cast<std::size_t>(17 + (I * 37) % 300));
            for (std::size_t J = 0; J < F.size(); ++J) {
                F[J] = static_cast<std::uint8_t>(I * 31 + static_cast<int>(J));
            }
            Frames.push_back(std::move(F));
        }
        return Frames;
    }

    /** Asserts Drained read exactly Frames, back to back from time 0. */
    void ExpectFrames(const Drained& D, const std::vector<ByteVec>& Frames) {
        ASSERT_FALSE(D.Code) << D.Message;
        ASSERT_EQ(D.Payloads.size(), Frames.size());
        for (std::size_t I = 0; I < Frames.size(); ++I) {
            EXPECT_EQ(D.Payloads[I], Frames[I]) << "frame " << I;
            EXPECT_EQ(D.Samples[I].DecodeTime, I * Frame) << "frame " << I;
            EXPECT_EQ(D.Samples[I].Duration, Frame) << "frame " << I;
        }
    }

    /** Offset of the first box of Type at or after From (fails the test if missing). */
    std::size_t At(const ByteVec& Bytes, const char* Type, std::size_t From = 0) {
        const std::size_t Found = FindType(Bytes, Type, From);
        EXPECT_LT(Found, Bytes.size()) << Type << " not found";
        return Found;
    }

    void Put32At(ByteVec& Bytes, std::size_t Where, std::uint32_t Value) { SetSize(Bytes, Where, Value); }
    void Put64At(ByteVec& Bytes, std::size_t Where, std::uint64_t Value) {
        Put32At(Bytes, Where, static_cast<std::uint32_t>(Value >> 32));
        Put32At(Bytes, Where + 4, static_cast<std::uint32_t>(Value));
    }

    // sidx v0 body layout after the 8-byte header: version/flags 4, reference_ID 4, timescale 4,
    // earliest_presentation_time 4, first_offset 4, reserved 2, reference_count 2, then 12-byte refs.
    constexpr std::size_t SidxTimescale = 16;
    constexpr std::size_t SidxFirstOffset = 24;
    constexpr std::size_t SidxFirstRef = 32;
} // namespace

// --- Valid files -----------------------------------------------------------------------------

TEST(Mp4SampleReader, ReadsEveryFrameOfAnIndexedFragmentedFile) {
    Spec S;
    S.Frames = VariedFrames(12);
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(MakeFragmented(S));
    ASSERT_TRUE(Reader);
    const Mp4SampleTrack& Track = Reader->GetTrack();
    EXPECT_EQ(Track.TrackId, 1u);
    EXPECT_EQ(Track.Timescale, 44100u);
    EXPECT_EQ(Track.SampleRate, 44100u);
    EXPECT_EQ(Track.Channels, 2u);
    EXPECT_EQ(Track.AudioObjectType, 2);
    EXPECT_EQ(Track.AudioSpecificConfig, AudioSpecificConfig(S));
    EXPECT_EQ(Track.Duration, 12u * Frame);
    EXPECT_EQ(Track.EditMediaTime, 0u);
    EXPECT_TRUE(Track.bFragmented);
    EXPECT_TRUE(Track.bIndexed);
    ExpectFrames(Drain(MakeFragmented(S)), S.Frames);
}

TEST(Mp4SampleReader, ReadsAFragmentedFileWithoutSidx) {
    Spec S;
    S.bWithSidx = false;
    S.Frames = VariedFrames(10);
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(MakeFragmented(S));
    ASSERT_TRUE(Reader);
    EXPECT_FALSE(Reader->GetTrack().bIndexed);
    EXPECT_EQ(Reader->GetTrack().Duration, 0u); // no sidx, no mehd, mdhd says 0: unknown
    ExpectFrames(Drain(MakeFragmented(S)), S.Frames);
}

TEST(Mp4SampleReader, ReadsThroughTheValidationGate) {
    Spec S;
    S.Frames = VariedFrames(12);
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Memory(MakeFragmented(S)));
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    ExpectFrames(Drain(*Gate), S.Frames);
}

TEST(Mp4SampleReader, ReadsANonFragmentedFile) {
    for (const int PerChunk : {1, 4, 5, 12, 64}) {
        Spec S;
        S.Frames = VariedFrames(12);
        S.FramesPerFragment = PerChunk;
        std::unique_ptr<Mp4SampleReader> Reader = OpenOk(MakeNonFragmented(S));
        ASSERT_TRUE(Reader) << PerChunk;
        EXPECT_FALSE(Reader->GetTrack().bFragmented);
        EXPECT_EQ(Reader->GetTrack().Duration, 12u * Frame);
        ExpectFrames(Drain(MakeNonFragmented(S)), S.Frames);
    }
}

TEST(Mp4SampleReader, ReportsTheEditListPriming) {
    Spec S;
    S.bWithEdts = true;
    S.EditMediaTime = 1600;
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(MakeFragmented(S));
    ASSERT_TRUE(Reader);
    EXPECT_EQ(Reader->GetTrack().EditMediaTime, 1600u);

    S.EditMediaTime = 44100 * 11; // 11 s of "priming" is not priming: ignored
    Reader = OpenOk(MakeFragmented(S));
    ASSERT_TRUE(Reader);
    EXPECT_EQ(Reader->GetTrack().EditMediaTime, 0u);
}

TEST(Mp4SampleReader, ReadsHeAacAndMono) {
    Spec S;
    S.AudioObjectType = 5;
    S.ChannelConfig = 1;
    S.EntryChannels = 1;
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(MakeFragmented(S));
    ASSERT_TRUE(Reader);
    EXPECT_EQ(Reader->GetTrack().AudioObjectType, 5);
    EXPECT_EQ(Reader->GetTrack().Channels, 1u);
    EXPECT_EQ(Reader->GetTrack().SampleRate, 44100u); // the core rate
    EXPECT_EQ(Reader->GetTrack().AudioSpecificConfig, AudioSpecificConfig(S));
}

TEST(Mp4SampleReader, SkipsPaddingBetweenFragments) {
    Spec S;
    S.Frames = VariedFrames(12);
    S.bWithSidx = false;
    ByteVec Bytes = MakeFragmented(S);
    const std::size_t Second = At(Bytes, "moof", At(Bytes, "moof") + 8);
    const ByteVec Padding = Join({Box("free", ByteVec(5, 0)), Box("styp", {'m', 's', 'd', 'h', 0, 0, 0, 0}), Box("skip", {})});
    Bytes.insert(Bytes.begin() + static_cast<std::ptrdiff_t>(Second), Padding.begin(), Padding.end());
    // The second fragment's trun data_offset is relative to its own moof, so it still holds.
    ExpectFrames(Drain(std::move(Bytes)), S.Frames);
}

// --- Seeking ---------------------------------------------------------------------------------

namespace {
    /** Seeks every kind of file the same way: start, mid-frame, frame edge, last frame, past the end. */
    void ExpectSeeks(const ByteVec& Bytes, const std::vector<ByteVec>& Frames) {
        std::unique_ptr<Mp4SampleReader> Reader = OpenOk(Bytes);
        ASSERT_TRUE(Reader);
        const std::uint64_t End = Frames.size() * Frame;
        const auto ExpectAt = [&](std::uint64_t Target, std::size_t FrameIndex) {
            Result<std::uint64_t> Landed = Reader->Seek(Target);
            ASSERT_TRUE(Landed) << Landed.error().ToString();
            EXPECT_EQ(*Landed, FrameIndex * Frame) << "seek to " << Target;
            Mp4Sample Sample;
            ByteVec Payload;
            Result<bool> Got = Reader->Next(Sample, Payload);
            ASSERT_TRUE(Got && *Got) << "seek to " << Target;
            EXPECT_EQ(Sample.DecodeTime, FrameIndex * Frame);
            EXPECT_EQ(Payload, Frames[FrameIndex]) << "seek to " << Target;
        };
        ExpectAt(0, 0);
        ExpectAt(5000, 4);              // inside frame 4 (4096..5120)
        ExpectAt(8 * Frame, 8);         // exactly on a frame (and fragment) edge
        ExpectAt(8 * Frame - 1, 7);     // the last sample of the previous fragment
        ExpectAt(End - 1, Frames.size() - 1);
        ExpectAt(3 * Frame + 10, 3);    // backwards
        Result<std::uint64_t> Past = Reader->Seek(End + 100000);
        ASSERT_TRUE(Past) << Past.error().ToString();
        EXPECT_EQ(*Past, End);
        Mp4Sample Sample;
        ByteVec Payload;
        Result<bool> Got = Reader->Next(Sample, Payload);
        ASSERT_TRUE(Got);
        EXPECT_FALSE(*Got) << "past the end, the stream is over";
        ExpectAt(0, 0); // and a seek back works
        // Reading on after a seek continues in order.
        for (std::size_t I = 1; I < Frames.size(); ++I) {
            Got = Reader->Next(Sample, Payload);
            ASSERT_TRUE(Got && *Got) << I;
            EXPECT_EQ(Payload, Frames[I]) << I;
        }
    }
} // namespace

TEST(Mp4SampleReader, SeeksThroughTheSidx) {
    Spec S;
    S.Frames = VariedFrames(12);
    ExpectSeeks(MakeFragmented(S), S.Frames);
}

TEST(Mp4SampleReader, SeeksByWalkingFragmentHeadersWithoutSidx) {
    Spec S;
    S.bWithSidx = false;
    S.Frames = VariedFrames(12);
    ExpectSeeks(MakeFragmented(S), S.Frames);
}

TEST(Mp4SampleReader, SeeksInANonFragmentedFile) {
    Spec S;
    S.FramesPerFragment = 5;
    S.Frames = VariedFrames(12);
    ExpectSeeks(MakeNonFragmented(S), S.Frames);
}

TEST(Mp4SampleReader, ASeekReadsNoPayloadOfEarlierFragments) {
    for (const bool bSidx : {true, false}) {
        Spec S;
        S.bWithSidx = bSidx;
        S.Fragments = 4;
        S.Frames = VariedFrames(16);
        const ByteVec Bytes = MakeFragmented(S);
        // The mdat bodies of the first three fragments.
        std::vector<std::pair<std::uint64_t, std::uint64_t>> Payloads;
        std::size_t From = 0;
        for (int I = 0; I < 3; ++I) {
            const std::size_t Mdat = At(Bytes, "mdat", From);
            const std::uint32_t Size = (std::uint32_t{Bytes[Mdat]} << 24) | (std::uint32_t{Bytes[Mdat + 1]} << 16) | (std::uint32_t{Bytes[Mdat + 2]} << 8) | Bytes[Mdat + 3];
            Payloads.emplace_back(Mdat + 8, Mdat + Size);
            From = Mdat + Size;
        }
        const std::size_t LastMoof = At(Bytes, "moof", From);
        auto Source = std::make_shared<RecordingSource>(Bytes);
        Result<std::unique_ptr<Mp4SampleReader>> Reader = Mp4SampleReader::Open(Source);
        ASSERT_TRUE(Reader) << Reader.error().ToString();
        Source->Reads.clear();
        Result<std::uint64_t> Landed = (*Reader)->Seek(13 * Frame + 1);
        ASSERT_TRUE(Landed) << Landed.error().ToString();
        EXPECT_EQ(*Landed, 13u * Frame);
        for (const auto& [ReadStart, ReadEnd] : Source->Reads) {
            for (const auto& [PayloadStart, PayloadEnd] : Payloads) {
                EXPECT_FALSE(ReadStart < PayloadEnd && PayloadStart < ReadEnd)
                    << (bSidx ? "sidx" : "walk") << ": seek read [" << ReadStart << ", " << ReadEnd << ") inside an earlier payload";
            }
            if (bSidx) {
                EXPECT_GE(ReadStart, LastMoof) << "with a sidx, a seek goes straight to its fragment";
            }
        }
        Mp4Sample Sample;
        ByteVec Payload;
        Result<bool> Got = (*Reader)->Next(Sample, Payload);
        ASSERT_TRUE(Got && *Got);
        EXPECT_EQ(Payload, S.Frames[13]);
    }
}

TEST(Mp4SampleReader, ASeekClearsAnEarlierFailure) {
    Spec S;
    S.bWithSidx = false;
    ByteVec Bytes = MakeFragmented(S);
    // Break the second fragment's moof type: the first fragment reads, the second fails.
    const std::size_t Second = At(Bytes, "moof", At(Bytes, "moof") + 8);
    std::memcpy(&Bytes[Second + 4], "junk", 4);
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(Bytes);
    ASSERT_TRUE(Reader);
    Mp4Sample Sample;
    ByteVec Payload;
    for (int I = 0; I < 4; ++I) {
        ASSERT_TRUE(Reader->Next(Sample, Payload).value_or(false));
    }
    Result<bool> Failed = Reader->Next(Sample, Payload);
    ASSERT_FALSE(Failed);
    EXPECT_EQ(Failed.error().Code, ErrorCode::DecodeError);
    EXPECT_FALSE(Reader->Next(Sample, Payload)) << "a failed reader stays failed";
    ASSERT_TRUE(Reader->Seek(0));
    ASSERT_TRUE(Reader->Next(Sample, Payload).value_or(false)) << "a seek recovers it";
    EXPECT_EQ(Sample.DecodeTime, 0u);
}

// --- Malformed input -------------------------------------------------------------------------

TEST(Mp4SampleReaderMalformed, EveryTruncationIsRefused) {
    Spec S;
    S.Frames = VariedFrames(9);
    const ByteVec Full = MakeFragmented(S);
    for (std::size_t Cut = 0; Cut < Full.size(); ++Cut) {
        // With a sidx, every cut leaves a segment running past the end of the file.
        const Drained D = Drain(ByteVec(Full.begin(), Full.begin() + static_cast<std::ptrdiff_t>(Cut)));
        ASSERT_EQ(D.Code, ErrorCode::DecodeError) << "cut at " << Cut;
    }
}

TEST(Mp4SampleReaderMalformed, TruncationsWithoutSidxGiveAPrefixOrAnError) {
    for (const bool bFragmented : {true, false}) {
        Spec S;
        S.bWithSidx = false;
        S.Frames = VariedFrames(9);
        const ByteVec Full = bFragmented ? MakeFragmented(S) : MakeNonFragmented(S);
        for (std::size_t Cut = 0; Cut < Full.size(); ++Cut) {
            const Drained D = Drain(ByteVec(Full.begin(), Full.begin() + static_cast<std::ptrdiff_t>(Cut)));
            if (!D.Code) {
                // Only a cut on a fragment boundary leaves a valid file: the fragments before it.
                ASSERT_TRUE(bFragmented) << "cut at " << Cut;
                ASSERT_LE(D.Payloads.size(), S.Frames.size());
                for (std::size_t I = 0; I < D.Payloads.size(); ++I) {
                    ASSERT_EQ(D.Payloads[I], S.Frames[I]) << "cut at " << Cut;
                }
            } else {
                ASSERT_EQ(D.Code, ErrorCode::DecodeError) << "cut at " << Cut;
            }
        }
    }
}

TEST(Mp4SampleReaderMalformed, BoxSizesAreChecked) {
    const ByteVec Good = MakeFragmented(Spec{});
    const std::size_t Moov = At(Good, "moov");
    const std::size_t Mdat = At(Good, "mdat");
    for (const std::uint32_t Size : {0u, 1u, 4u, 7u, 0x7FFF'FFFFu, 0xFFFF'FFFFu}) {
        ByteVec Bytes = Good;
        Put32At(Bytes, Moov, Size);
        ExpectMalformed(Bytes, "moov size");
        Bytes = Good;
        Put32At(Bytes, Mdat, Size);
        ExpectMalformed(Bytes, "mdat size");
        Bytes = Good;
        Put32At(Bytes, 0, Size);
        ExpectMalformed(Bytes, "ftyp size");
    }
    // Every child box inside moov, grown by one byte, breaks the tiling of its parent.
    for (const char* Type : {"mvhd", "trak", "tkhd", "mdia", "mdhd", "hdlr", "minf", "stbl", "stsd", "mp4a", "esds", "mvex", "trex"}) {
        ByteVec Bytes = Good;
        const std::size_t Box = At(Bytes, Type);
        const std::uint32_t Size = (std::uint32_t{Bytes[Box]} << 24) | (std::uint32_t{Bytes[Box + 1]} << 16) | (std::uint32_t{Bytes[Box + 2]} << 8) | Bytes[Box + 3];
        Put32At(Bytes, Box, Size + 1);
        ExpectMalformed(Bytes, Type);
        Put32At(Bytes, Box, 0xFFFF'FFF0u);
        ExpectMalformed(Bytes, Type);
    }
}

TEST(Mp4SampleReaderMalformed, HugeLargeSizesAreRefused) {
    const ByteVec Good = MakeFragmented(Spec{});
    const std::size_t Moov = At(Good, "moov");
    for (const std::uint64_t Large : {std::uint64_t{0}, std::uint64_t{15}, std::uint64_t{1} << 40, std::uint64_t{1} << 63, ~std::uint64_t{0}}) {
        // A 64-bit free box after ftyp, claiming far more than the file.
        ByteVec Free;
        Put32(Free, 1);
        Free.insert(Free.end(), {'f', 'r', 'e', 'e'});
        Put64(Free, Large);
        ByteVec Bytes = Good;
        Bytes.insert(Bytes.begin() + static_cast<std::ptrdiff_t>(Moov), Free.begin(), Free.end());
        ExpectMalformed(Bytes, "64-bit free size");
    }
    // A 64-bit size is only taken for mdat, free and skip: a 64-bit moov is refused.
    ByteVec Bytes(Good.begin(), Good.begin() + static_cast<std::ptrdiff_t>(Moov));
    const std::uint32_t MoovSize = (std::uint32_t{Good[Moov]} << 24) | (std::uint32_t{Good[Moov + 1]} << 16) | (std::uint32_t{Good[Moov + 2]} << 8) | Good[Moov + 3];
    Put32(Bytes, 1);
    Bytes.insert(Bytes.end(), {'m', 'o', 'o', 'v'});
    Put64(Bytes, MoovSize + 8ull);
    Bytes.insert(Bytes.end(), Good.begin() + static_cast<std::ptrdiff_t>(Moov) + 8, Good.end());
    ExpectMalformed(Bytes, "64-bit moov");
}

TEST(Mp4SampleReaderMalformed, SidxOutOfRangeIsRefused) {
    const ByteVec Good = MakeFragmented(Spec{});
    const std::size_t Sidx = At(Good, "sidx");
    const auto Patched = [&](std::size_t Field, std::uint32_t Value) {
        ByteVec Bytes = Good;
        Put32At(Bytes, Sidx + Field, Value);
        return Bytes;
    };
    ExpectMalformed(Patched(SidxFirstOffset, 0x7FFF'FFFFu), "first_offset past the end");
    ExpectMalformed(Patched(SidxFirstOffset, static_cast<std::uint32_t>(Good.size())), "first_offset past the end");
    ExpectMalformed(Patched(SidxFirstRef, 0x7FFF'FFFFu), "referenced_size past the end");
    ExpectMalformed(Patched(SidxFirstRef, 0x8000'0100u), "hierarchical reference");
    ExpectMalformed(Patched(SidxFirstRef, 3u), "referenced_size below a box header");
    ExpectMalformed(Patched(SidxTimescale, 0u), "timescale 0");
    ExpectMalformed(Patched(SidxFirstRef - 4, 0x0000'FFFFu), "reference_count larger than the box");
    ExpectMalformed(Patched(SidxFirstRef - 4, 0u), "reference_count 0");
    // first_offset into the middle of the first fragment: the segments no longer start on a box.
    for (const std::uint32_t Into : {8u, 9u, 60u, 120u}) {
        ExpectMalformed(Patched(SidxFirstOffset, Into), "first_offset inside a fragment");
    }
    // A sidx before the moov, or two of them.
    ByteVec Twice = Good;
    const std::uint32_t SidxSize = (std::uint32_t{Good[Sidx]} << 24) | (std::uint32_t{Good[Sidx + 1]} << 16) | (std::uint32_t{Good[Sidx + 2]} << 8) | Good[Sidx + 3];
    const ByteVec SidxBox(Good.begin() + static_cast<std::ptrdiff_t>(Sidx), Good.begin() + static_cast<std::ptrdiff_t>(Sidx + SidxSize));
    Twice.insert(Twice.begin() + static_cast<std::ptrdiff_t>(Sidx), SidxBox.begin(), SidxBox.end());
    ExpectMalformed(Twice, "two sidx boxes");
    ByteVec Early = Good;
    Early.erase(Early.begin() + static_cast<std::ptrdiff_t>(Sidx), Early.begin() + static_cast<std::ptrdiff_t>(Sidx + SidxSize));
    Early.insert(Early.begin() + static_cast<std::ptrdiff_t>(At(Early, "moov")), SidxBox.begin(), SidxBox.end());
    ExpectMalformed(Early, "sidx before moov");
}

TEST(Mp4SampleReaderMalformed, SidxSegmentsThatDisagreeWithTheFragmentsFailCleanly) {
    // Referenced sizes that still fit the file but don't land on fragment boundaries: the next
    // segment starts mid-fragment, which a seek into it must refuse.
    Spec S;
    S.Fragments = 3;
    ByteVec Bytes = MakeFragmented(S);
    const std::size_t Sidx = At(Bytes, "sidx");
    Put32At(Bytes, Sidx + SidxFirstRef, 100); // first segment 100 bytes: ends inside fragment 1
    std::unique_ptr<Mp4SampleReader> Reader = OpenOk(Bytes);
    ASSERT_TRUE(Reader);
    Result<std::uint64_t> Landed = Reader->Seek(4 * Frame + 1);
    ASSERT_FALSE(Landed) << "landed at " << *Landed;
    EXPECT_EQ(Landed.error().Code, ErrorCode::DecodeError);
}

TEST(Mp4SampleReaderMalformed, FragmentsAreChecked) {
    {
        Spec S;
        S.DataOffsetSkew = 100000;
        ExpectMalformed(MakeFragmented(S), "samples past the mdat");
    }
    {
        Spec S;
        S.DataOffsetSkew = -1000;
        ExpectMalformed(MakeFragmented(S), "samples before the mdat");
    }
    {
        Spec S;
        S.DataOffsetSkew = 1; // one byte off: the last sample runs one byte past its mdat
        ExpectMalformed(MakeFragmented(S), "samples one byte past the mdat");
    }
    for (const std::uint32_t Count : {5u, 1000u, 0x7FFF'FFFFu, 0xFFFF'FFFFu}) {
        Spec S;
        S.TrunCountOverride = Count;
        ExpectMalformed(MakeFragmented(S), "trun sample_count larger than the box");
    }
    {
        Spec S;
        S.FragmentTrackId = 9;
        ExpectMalformed(MakeFragmented(S), "fragment for another track");
    }
    const ByteVec Good = MakeFragmented(Spec{});
    {
        ByteVec Bytes = Good;
        Put32At(Bytes, At(Bytes, "tfhd") + 16, 0); // default_sample_duration 0
        ExpectMalformed(Bytes, "zero sample duration");
    }
    {
        ByteVec Bytes = Good;
        const std::size_t Trun = At(Bytes, "trun");
        Put32At(Bytes, Trun + 20, 0); // the first sample's size
        ExpectMalformed(Bytes, "zero sample size");
        Put32At(Bytes, Trun + 20, Mp4Limits::MaxSampleBytes + 1);
        ExpectMalformed(Bytes, "sample larger than any AAC frame");
    }
    for (const std::uint64_t Time : {std::uint64_t{1} << 62 | 1, std::uint64_t{1} << 63, ~std::uint64_t{0}}) {
        ByteVec Bytes = Good;
        Put64At(Bytes, At(Bytes, "tfdt") + 12, Time);
        ExpectMalformed(Bytes, "tfdt out of range");
    }
    {
        ByteVec Bytes = Good;
        const std::size_t Mdat = At(Bytes, "mdat");
        std::memcpy(&Bytes[Mdat + 4], "free", 4);
        ExpectMalformed(Bytes, "moof not followed by its mdat");
    }
    {
        ByteVec Bytes = Good;
        Put32At(Bytes, At(Bytes, "moof"), 2u * 1024 * 1024); // a moof over the 1 MB cap
        ExpectMalformed(Bytes, "huge moof");
    }
}

TEST(Mp4SampleReaderMalformed, HeaderShapesAreChecked) {
    {
        Spec S;
        S.AudioObjectType = 1; // AAC Main
        ExpectMalformed(MakeFragmented(S), "AAC Main");
    }
    {
        Spec S;
        S.ChannelConfig = 6;
        ExpectMalformed(MakeFragmented(S), "5.1");
    }
    {
        Spec S;
        S.ChannelConfig = 0;
        ExpectMalformed(MakeFragmented(S), "program_config_element channels");
    }
    {
        Spec S;
        S.FrequencyIndex = 13; // reserved
        ExpectMalformed(MakeFragmented(S), "reserved frequency index");
    }
    {
        Spec S;
        S.Handler = "vide";
        ExpectMalformed(MakeFragmented(S), "video handler");
    }
    {
        Spec S;
        S.Codec = "Opus";
        ExpectMalformed(MakeFragmented(S), "not mp4a");
    }
    {
        Spec S;
        S.ObjectTypeIndication = 0x6B; // MP3
        ExpectMalformed(MakeFragmented(S), "MP3 object type");
    }
    {
        Spec S;
        S.Tracks = 2;
        ExpectMalformed(MakeFragmented(S), "two tracks");
    }
    {
        Spec S;
        S.StszCountOverride = 5; // samples in the moov of a fragmented file
        ExpectMalformed(MakeFragmented(S), "samples in a fragmented moov");
    }
    const ByteVec Good = MakeFragmented(Spec{});
    ExpectMalformed(ByteVec(Good.begin() + static_cast<std::ptrdiff_t>(At(Good, "moov")), Good.end()), "no ftyp");
    {
        ByteVec Bytes = Good;
        std::memcpy(&Bytes[At(Bytes, "moov") + 4], "abcd", 4);
        ExpectMalformed(Bytes, "unknown top-level box and no moov");
    }
    ExpectMalformed(ByteVec{}, "empty");
    ExpectMalformed(ByteVec(64, 0), "zeros");
    ExpectMalformed(ByteVec(64, 0xFF), "ones");
}

TEST(Mp4SampleReaderMalformed, NonFragmentedTablesAreChecked) {
    Spec S;
    S.Frames = VariedFrames(8);
    S.FramesPerFragment = 4;
    const ByteVec Good = MakeNonFragmented(S);
    const std::size_t Stco = At(Good, "stco");
    {
        ByteVec Bytes = Good;
        Put32At(Bytes, Stco + 16, 0x7FFF'FFF0u); // first chunk offset past the end
        ExpectMalformed(Bytes, "chunk past the end");
        Put32At(Bytes, Stco + 16, 0); // a chunk over the ftyp, outside every mdat
        ExpectMalformed(Bytes, "chunk outside the mdat");
    }
    {
        ByteVec Bytes = Good;
        Put32At(Bytes, Stco + 12, 0x0FFF'FFFFu); // entry_count larger than the box
        ExpectMalformed(Bytes, "stco count");
    }
    {
        ByteVec Bytes = Good;
        const std::size_t Stts = At(Bytes, "stts");
        Put32At(Bytes, Stts + 16, 7); // stts says 7 samples, stsz 8
        ExpectMalformed(Bytes, "stts and stsz disagree");
        Put32At(Bytes, Stts + 16, 8);
        Put32At(Bytes, Stts + 20, 0); // delta 0
        ExpectMalformed(Bytes, "zero duration");
    }
    {
        ByteVec Bytes = Good;
        const std::size_t Stsc = At(Bytes, "stsc");
        Put32At(Bytes, Stsc + 16, 2); // first_chunk must be 1
        ExpectMalformed(Bytes, "stsc first chunk");
        Put32At(Bytes, Stsc + 16, 1);
        Put32At(Bytes, Stsc + 20, 0x7FFF'FFFFu); // samples per chunk
        ExpectMalformed(Bytes, "stsc samples per chunk");
    }
    {
        ByteVec Bytes = Good;
        const std::size_t Stsz = At(Bytes, "stsz");
        Put32At(Bytes, Stsz + 16, 0x00FF'FFFFu); // sample_count larger than the box
        ExpectMalformed(Bytes, "stsz count");
        Put32At(Bytes, Stsz + 16, 8);
        Put32At(Bytes, Stsz + 12, 0x10000u); // fixed sample size over the cap
        ExpectMalformed(Bytes, "stsz fixed size");
    }
    {
        ByteVec Bytes = Good;
        Bytes.resize(At(Bytes, "mdat")); // no mdat at all
        ExpectMalformed(Bytes, "no mdat");
    }
}

TEST(Mp4SampleReaderMalformed, BoxCountsAreBounded) {
    // 300,000 empty free boxes between the header and the fragments: over the top-level cap.
    Spec S;
    S.bWithSidx = false;
    const ByteVec Good = MakeFragmented(S);
    const std::size_t FirstMoof = At(Good, "moof");
    ByteVec Flood;
    Flood.reserve(300000 * 8);
    for (int I = 0; I < 300000; ++I) {
        Put32(Flood, 8);
        Flood.insert(Flood.end(), {'f', 'r', 'e', 'e'});
    }
    ByteVec Bytes = Good;
    Bytes.insert(Bytes.begin() + static_cast<std::ptrdiff_t>(FirstMoof), Flood.begin(), Flood.end());
    ExpectMalformed(Bytes, "box flood before the fragments");
    // The same flood between two fragments: caught while reading.
    Bytes = Good;
    const std::size_t SecondMoof = At(Bytes, "moof", FirstMoof + 8);
    Bytes.insert(Bytes.begin() + static_cast<std::ptrdiff_t>(SecondMoof), Flood.begin(), Flood.end());
    ExpectMalformed(Bytes, "box flood between fragments");
    // 5,000 children in one moov: over the per-parent cap.
    Spec Many;
    for (int I = 0; I < 5000; ++I) {
        const ByteVec Free = Box("free", {});
        Many.MoovExtra.insert(Many.MoovExtra.end(), Free.begin(), Free.end());
    }
    ExpectMalformed(MakeFragmented(Many), "moov with 5,000 children");
}

TEST(Mp4SampleReaderMalformed, ANestingBombIsNeverWalked) {
    // 100,000 nested udta boxes inside moov (800 KB, under the moov cap). The reader descends
    // only into the boxes it knows (a fixed nesting in code), so udta stays opaque: no recursion.
    constexpr std::size_t Depth = 100000;
    ByteVec Bomb;
    Bomb.reserve(Depth * 8);
    for (std::size_t I = 0; I < Depth; ++I) {
        Put32(Bomb, static_cast<std::uint32_t>((Depth - I) * 8));
        Bomb.insert(Bomb.end(), {'u', 'd', 't', 'a'});
    }
    Spec S;
    S.MoovExtra = Bomb;
    S.Frames = VariedFrames(12);
    ExpectFrames(Drain(MakeFragmented(S)), S.Frames);
    // The same bomb where the reader does descend (inside stsd's sample entry) is refused.
    Spec Deep;
    ByteVec Nested;
    Nested.reserve(Depth * 8);
    for (std::size_t I = 0; I < Depth; ++I) {
        Put32(Nested, static_cast<std::uint32_t>((Depth - I) * 8));
        Nested.insert(Nested.end(), {'t', 'r', 'a', 'k'});
    }
    Deep.MoovExtra = Nested; // a second (nested) trak: refused, without recursing
    ExpectMalformed(MakeFragmented(Deep), "nested trak bomb");
}

TEST(Mp4SampleReaderMalformed, ASourceShorterThanItsSizeIsAnError) {
    Spec S;
    const ByteVec Good = MakeFragmented(S);
    for (const std::uint64_t Missing : {std::uint64_t{1}, std::uint64_t{200}, std::uint64_t{1000}}) {
        ByteVec Bytes(Good.begin(), Good.end() - static_cast<std::ptrdiff_t>(Missing));
        const Drained D = Drain(std::make_shared<ShortSource>(std::move(Bytes), Good.size()));
        EXPECT_EQ(D.Code, ErrorCode::DecodeError) << Missing << ": " << D.Message;
    }
    EXPECT_FALSE(Mp4SampleReader::Open(nullptr));
}

// --- Deterministic mutation loop -------------------------------------------------------------
// libFuzzer runs the same entry point (tests/fuzz/Mp4SampleReaderFuzz.cpp) when it is
// available; this loop is the always-on version: fixed seeds, so a failure reproduces.

namespace {
    /** xorshift64*: small, fast, deterministic. */
    struct Rng {
        std::uint64_t State;
        std::uint64_t Next() {
            State ^= State >> 12;
            State ^= State << 25;
            State ^= State >> 27;
            return State * 0x2545F4914F6CDD1Dull;
        }
        std::size_t Below(std::size_t N) { return N == 0 ? 0 : static_cast<std::size_t>(Next() % N); }
    };

    /** Offsets that look like box headers (a size, then four printable type characters). */
    std::vector<std::size_t> BoxHeaders(const ByteVec& Bytes) {
        std::vector<std::size_t> Out;
        for (std::size_t I = 0; I + 8 <= Bytes.size(); ++I) {
            bool bType = true;
            for (std::size_t J = 4; J < 8; ++J) {
                bType = bType && ((Bytes[I + J] >= 'a' && Bytes[I + J] <= 'z') || Bytes[I + J] == ' ' || (Bytes[I + J] >= '0' && Bytes[I + J] <= '9'));
            }
            if (bType) {
                Out.push_back(I);
            }
        }
        return Out;
    }

    /** One to four random edits, biased towards the fields that matter: sizes, counts, offsets. */
    ByteVec Mutate(ByteVec Bytes, const std::vector<std::size_t>& Headers, Rng& R) {
        static constexpr std::uint32_t Interesting[] = {0, 1, 7, 8, 9, 16, 0xFF, 0x100, 0x7FFF, 0xFFFF, 0x10000, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFE, 0xFFFF'FFFF};
        const int Edits = 1 + static_cast<int>(R.Below(4));
        for (int E = 0; E < Edits && !Bytes.empty(); ++E) {
            switch (R.Below(8)) {
                case 0: Bytes[R.Below(Bytes.size())] ^= static_cast<std::uint8_t>(1u << R.Below(8)); break;
                case 1: Bytes[R.Below(Bytes.size())] = static_cast<std::uint8_t>(R.Next()); break;
                case 2:
                case 3: { // a box size, nudged or replaced
                    if (Headers.empty()) {
                        break;
                    }
                    const std::size_t H = Headers[R.Below(Headers.size())];
                    if (H + 4 > Bytes.size()) {
                        break;
                    }
                    const std::uint32_t Old = (std::uint32_t{Bytes[H]} << 24) | (std::uint32_t{Bytes[H + 1]} << 16) | (std::uint32_t{Bytes[H + 2]} << 8) | Bytes[H + 3];
                    const std::uint32_t New = R.Below(2) ? Old + static_cast<std::uint32_t>(R.Below(33)) - 16u : Interesting[R.Below(std::size(Interesting))];
                    SetSize(Bytes, H, New);
                    break;
                }
                case 4: { // a 32-bit field anywhere (counts, offsets, times)
                    if (Bytes.size() < 4) {
                        break;
                    }
                    SetSize(Bytes, R.Below(Bytes.size() - 3), Interesting[R.Below(std::size(Interesting))]);
                    break;
                }
                case 5: Bytes.resize(R.Below(Bytes.size())); break; // truncate
                case 6: { // delete a span
                    const std::size_t From = R.Below(Bytes.size());
                    const std::size_t Count = std::min(Bytes.size() - From, 1 + R.Below(64));
                    Bytes.erase(Bytes.begin() + static_cast<std::ptrdiff_t>(From), Bytes.begin() + static_cast<std::ptrdiff_t>(From + Count));
                    break;
                }
                default: { // duplicate a span somewhere else
                    const std::size_t From = R.Below(Bytes.size());
                    const std::size_t Count = std::min(Bytes.size() - From, 1 + R.Below(256));
                    const ByteVec Span(Bytes.begin() + static_cast<std::ptrdiff_t>(From), Bytes.begin() + static_cast<std::ptrdiff_t>(From + Count));
                    const std::size_t To = R.Below(Bytes.size() + 1);
                    Bytes.insert(Bytes.begin() + static_cast<std::ptrdiff_t>(To), Span.begin(), Span.end());
                    break;
                }
            }
        }
        return Bytes;
    }

    /** Seeks a reader to a few times and reads a little after each; checks the same invariants. */
    void SeekAround(const ByteVec& Bytes, Rng& R) {
        Result<std::unique_ptr<Mp4SampleReader>> Reader = Mp4SampleReader::Open(Memory(Bytes));
        if (!Reader) {
            return;
        }
        Mp4Sample Sample;
        ByteVec Payload;
        for (int I = 0; I < 3; ++I) {
            const std::uint64_t Target = R.Below(2) ? R.Below(20 * Frame) : R.Next();
            Result<std::uint64_t> Landed = (*Reader)->Seek(Target);
            if (!Landed) {
                ASSERT_EQ(Landed.error().Code, ErrorCode::DecodeError) << Landed.error().ToString();
                continue;
            }
            for (int J = 0; J < 3; ++J) {
                Result<bool> Got = (*Reader)->Next(Sample, Payload);
                if (!Got) {
                    ASSERT_EQ(Got.error().Code, ErrorCode::DecodeError) << Got.error().ToString();
                    break;
                }
                if (!*Got) {
                    break;
                }
                ASSERT_LE(Sample.Offset + Sample.Size, Bytes.size());
                ASSERT_EQ(Payload.size(), Sample.Size);
            }
        }
    }
} // namespace

TEST(Mp4SampleReaderFuzz, DeterministicMutationsNeverCrashOrMisbehave) {
    std::vector<ByteVec> Bases;
    {
        Spec S;
        S.Frames = VariedFrames(12);
        Bases.push_back(MakeFragmented(S));
        S.bWithSidx = false;
        Bases.push_back(MakeFragmented(S));
        S.bWithSidx = true;
        S.bWithEdts = true;
        S.EditMediaTime = 2112;
        Bases.push_back(MakeFragmented(S));
    }
    {
        Spec S;
        S.Frames = VariedFrames(11);
        S.FramesPerFragment = 3;
        Bases.push_back(MakeNonFragmented(S));
    }
    {
        Spec S;
        S.AudioObjectType = 5;
        S.ChannelConfig = 1;
        S.Fragments = 2;
        S.FramesPerFragment = 2;
        Bases.push_back(MakeFragmented(S));
    }
    constexpr int PerBase = 900;
    int Opened = 0;
    int ReadToEnd = 0;
    int GateOpened = 0;
    for (std::size_t B = 0; B < Bases.size(); ++B) {
        const std::vector<std::size_t> Headers = BoxHeaders(Bases[B]);
        Rng R{0x9E3779B97F4A7C15ull ^ (B + 1)};
        for (int I = 0; I < PerBase; ++I) {
            const ByteVec Bytes = Mutate(Bases[B], Headers, R);
            SCOPED_TRACE(testing::Message() << "base " << B << " iteration " << I);
            const Drained Raw = Drain(Bytes);
            ASSERT_TRUE(!Raw.Code || Raw.Code == ErrorCode::DecodeError) << Raw.Message;
            Opened += !Raw.Code || !Raw.Samples.empty();
            ReadToEnd += !Raw.Code;
            SeekAround(Bytes, R);
            // Behind the gate, as the Android decoder runs it: same rules.
            Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Memory(Bytes));
            if (Gate) {
                ++GateOpened;
                const Drained Gated = Drain(*Gate);
                ASSERT_TRUE(!Gated.Code || Gated.Code == ErrorCode::DecodeError) << Gated.Message;
            } else {
                ASSERT_EQ(Gate.error().Code, ErrorCode::DecodeError) << Gate.error().ToString();
            }
            if (HasFatalFailure()) {
                return;
            }
        }
    }
    // The loop must reach past Open() often enough to exercise the fragment and table code.
    EXPECT_GT(ReadToEnd, PerBase / 10) << "opened " << Opened << ", through the gate " << GateOpened;
}
