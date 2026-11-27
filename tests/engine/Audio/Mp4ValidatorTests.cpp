// M6-23: the MP4 validation gate in front of Media Foundation. Every malformed file here is
// generated in the test; none of them may reach Media Foundation.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Mp4Validator.h"
#include "AacTestFile.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    using ByteVec = std::vector<std::uint8_t>;

    /** In-memory source that counts the furthest byte it was asked for. */
    class MemorySource final : public IByteSource {
    public:
        explicit MemorySource(ByteVec In) : Bytes(std::move(In)) {}
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override {
            if (Offset >= Bytes.size()) {
                return std::size_t{0};
            }
            const std::size_t N = std::min<std::size_t>(Out.size(), Bytes.size() - static_cast<std::size_t>(Offset));
            std::memcpy(Out.data(), Bytes.data() + Offset, N);
            HighestRead = std::max<std::uint64_t>(HighestRead, Offset + N);
            return N;
        }
        std::optional<std::uint64_t> Size() const override { return Bytes.size(); }
        ByteVec Bytes;
        std::atomic<std::uint64_t> HighestRead{0};
    };

    void Put16(ByteVec& B, std::uint32_t V) {
        B.push_back(static_cast<std::uint8_t>(V >> 8));
        B.push_back(static_cast<std::uint8_t>(V));
    }
    void Put32(ByteVec& B, std::uint32_t V) {
        for (int Shift = 24; Shift >= 0; Shift -= 8) {
            B.push_back(static_cast<std::uint8_t>(V >> Shift));
        }
    }
    void Put64(ByteVec& B, std::uint64_t V) {
        Put32(B, static_cast<std::uint32_t>(V >> 32));
        Put32(B, static_cast<std::uint32_t>(V));
    }
    void Zero(ByteVec& B, std::size_t N) { B.insert(B.end(), N, 0); }
    ByteVec Box(const char* Type, const ByteVec& Body) {
        ByteVec B;
        Put32(B, static_cast<std::uint32_t>(Body.size() + 8));
        B.insert(B.end(), Type, Type + 4);
        B.insert(B.end(), Body.begin(), Body.end());
        return B;
    }
    /** Version/flags header followed by Body. */
    ByteVec FullBox(const char* Type, std::uint8_t Version, std::uint32_t Flags, const ByteVec& Body) {
        ByteVec B{Version, static_cast<std::uint8_t>(Flags >> 16), static_cast<std::uint8_t>(Flags >> 8), static_cast<std::uint8_t>(Flags)};
        B.insert(B.end(), Body.begin(), Body.end());
        return Box(Type, B);
    }
    ByteVec Join(std::initializer_list<ByteVec> Parts) {
        ByteVec Out;
        for (const ByteVec& P : Parts) {
            Out.insert(Out.end(), P.begin(), P.end());
        }
        return Out;
    }

    /** Packs MSB-first bit fields. */
    struct BitWriter {
        ByteVec Bytes;
        int Used = 0;
        void Write(std::uint32_t Value, int Bits) {
            for (int I = Bits - 1; I >= 0; --I) {
                if (Used % 8 == 0) {
                    Bytes.push_back(0);
                }
                Bytes.back() = static_cast<std::uint8_t>(Bytes.back() | (((Value >> I) & 1u) << (7 - Used % 8)));
                ++Used;
            }
        }
    };

    /** Everything the synthetic file builder can vary. */
    struct Spec {
        const char* Codec = "mp4a";
        const char* Handler = "soun";
        std::uint8_t ObjectTypeIndication = 0x40;
        std::uint32_t AudioObjectType = 2;
        std::uint32_t FrequencyIndex = 4; // 44100
        std::uint32_t ChannelConfig = 2;
        std::uint16_t EntryChannels = 2;
        int Tracks = 1;
        std::uint32_t TrackId = 1;
        std::uint32_t FragmentTrackId = 1;
        bool bWithSidx = true;
        bool bWithEdts = false;
        std::uint32_t EditMediaTime = 1024;
        int Fragments = 3;
        int FramesPerFragment = 4;
        /** Frame payloads; empty = synthetic 200-byte frames. */
        std::vector<ByteVec> Frames;
        /** Extra bytes added to trun's data_offset (pushes samples outside the mdat). */
        std::int32_t DataOffsetSkew = 0;
        /** Overrides the trun sample_count field (0 = honest). */
        std::uint32_t TrunCountOverride = 0;
        /** Overrides stsz sample_count in moov (0 = honest empty table). */
        std::uint32_t StszCountOverride = 0;
        /** Extra child boxes inside moov. */
        ByteVec MoovExtra;
    };

    ByteVec AudioSpecificConfig(const Spec& S) {
        BitWriter W;
        W.Write(S.AudioObjectType, 5);
        W.Write(S.FrequencyIndex, 4);
        W.Write(S.ChannelConfig, 4);
        if (S.AudioObjectType == 5 || S.AudioObjectType == 29) {
            W.Write(3, 4); // extension rate 48000 index... any valid index
            W.Write(2, 5); // AAC-LC core
        }
        W.Write(0, 3); // GASpecificConfig: frameLengthFlag, dependsOnCoreCoder, extensionFlag
        return W.Bytes;
    }

    ByteVec Descriptor(std::uint8_t Tag, const ByteVec& Body) {
        ByteVec B{Tag, static_cast<std::uint8_t>(Body.size())};
        B.insert(B.end(), Body.begin(), Body.end());
        return B;
    }

    ByteVec Esds(const Spec& S) {
        ByteVec Dcd{S.ObjectTypeIndication, 0x15};
        Zero(Dcd, 3);         // bufferSizeDB
        Put32(Dcd, 128000);   // maxBitrate
        Put32(Dcd, 128000);   // avgBitrate
        const ByteVec DcdFull = Join({Dcd, Descriptor(0x05, AudioSpecificConfig(S))});
        ByteVec Es;
        Put16(Es, 0); // ES_ID
        Es.push_back(0);
        const ByteVec EsFull = Join({Es, Descriptor(0x04, DcdFull), Descriptor(0x06, {0x02})});
        return FullBox("esds", 0, 0, Descriptor(0x03, EsFull));
    }

    ByteVec SampleEntry(const Spec& S) {
        ByteVec B;
        Zero(B, 6);
        Put16(B, 1); // data_reference_index
        Zero(B, 8);  // version, revision, vendor
        Put16(B, S.EntryChannels);
        Put16(B, 16);
        Zero(B, 4);
        Put32(B, 44100u << 16);
        return Box(S.Codec, Join({B, Esds(S)}));
    }

    ByteVec Trak(const Spec& S, std::uint32_t TrackId) {
        ByteVec Tkhd;
        Zero(Tkhd, 8);
        Put32(Tkhd, TrackId);
        Zero(Tkhd, 4 + 4 + 8 + 4);
        Put16(Tkhd, 0x0100); // volume
        Zero(Tkhd, 2);
        for (std::uint32_t M : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) {
            Put32(Tkhd, M);
        }
        Zero(Tkhd, 8);
        ByteVec Mdhd;
        Zero(Mdhd, 8);
        Put32(Mdhd, 44100);
        Put32(Mdhd, 0);
        Put16(Mdhd, 0x55C4);
        Zero(Mdhd, 2);
        ByteVec Hdlr;
        Zero(Hdlr, 4);
        Hdlr.insert(Hdlr.end(), S.Handler, S.Handler + 4);
        Zero(Hdlr, 13);
        ByteVec Smhd;
        Zero(Smhd, 4);
        ByteVec DrefBody;
        Put32(DrefBody, 1);
        const ByteVec Dinf = Box("dinf", FullBox("dref", 0, 0, Join({DrefBody, FullBox("url ", 0, 1, {})})));
        ByteVec StsdBody;
        Put32(StsdBody, 1);
        ByteVec Empty;
        Put32(Empty, 0);
        ByteVec Stsz;
        Put32(Stsz, 0);
        Put32(Stsz, S.StszCountOverride);
        const ByteVec Stbl = Box("stbl", Join({FullBox("stsd", 0, 0, Join({StsdBody, SampleEntry(S)})), FullBox("stts", 0, 0, Empty), FullBox("stsc", 0, 0, Empty),
                                               FullBox("stsz", 0, 0, Stsz), FullBox("stco", 0, 0, Empty)}));
        const ByteVec Minf = Box("minf", Join({FullBox("smhd", 0, 0, Smhd), Dinf, Stbl}));
        const ByteVec Mdia = Box("mdia", Join({FullBox("mdhd", 0, 0, Mdhd), FullBox("hdlr", 0, 0, Hdlr), Minf}));
        ByteVec Edts;
        if (S.bWithEdts) {
            ByteVec Elst;
            Put32(Elst, 1);
            Put32(Elst, 0);
            Put32(Elst, S.EditMediaTime);
            Put32(Elst, 0x00010000);
            Edts = Box("edts", FullBox("elst", 0, 0, Elst));
        }
        return Box("trak", Join({FullBox("tkhd", 0, 3, Tkhd), Edts, Mdia}));
    }

    ByteVec Moov(const Spec& S) {
        ByteVec Mvhd;
        Zero(Mvhd, 8);
        Put32(Mvhd, 1000);
        Put32(Mvhd, 0);
        Put32(Mvhd, 0x00010000);
        Put16(Mvhd, 0x0100);
        Zero(Mvhd, 10);
        for (std::uint32_t M : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) {
            Put32(Mvhd, M);
        }
        Zero(Mvhd, 24);
        Put32(Mvhd, 2);
        ByteVec Traks;
        for (int T = 0; T < S.Tracks; ++T) {
            const ByteVec One = Trak(S, S.TrackId + static_cast<std::uint32_t>(T));
            Traks.insert(Traks.end(), One.begin(), One.end());
        }
        ByteVec Trex;
        Put32(Trex, S.TrackId);
        Put32(Trex, 1);
        Put32(Trex, 1024);
        Put32(Trex, 0);
        Put32(Trex, 0);
        return Box("moov", Join({FullBox("mvhd", 0, 0, Mvhd), Traks, Box("mvex", FullBox("trex", 0, 0, Trex)), S.MoovExtra}));
    }

    ByteVec Fragment(const Spec& S, std::uint32_t Sequence, const std::vector<ByteVec>& Frames, std::uint64_t BaseTime) {
        auto Build = [&](std::int32_t DataOffset) {
            ByteVec Mfhd;
            Put32(Mfhd, Sequence);
            ByteVec Tfhd;
            Put32(Tfhd, S.FragmentTrackId);
            Put32(Tfhd, 1024); // default_sample_duration
            ByteVec Tfdt;
            Put64(Tfdt, BaseTime);
            ByteVec Trun;
            Put32(Trun, S.TrunCountOverride ? S.TrunCountOverride : static_cast<std::uint32_t>(Frames.size()));
            Put32(Trun, static_cast<std::uint32_t>(DataOffset));
            for (const ByteVec& F : Frames) {
                Put32(Trun, static_cast<std::uint32_t>(F.size()));
            }
            const ByteVec Traf = Box("traf", Join({FullBox("tfhd", 0, 0x020008, Tfhd), FullBox("tfdt", 1, 0, Tfdt), FullBox("trun", 0, 0x000201, Trun)}));
            return Box("moof", Join({FullBox("mfhd", 0, 0, Mfhd), Traf}));
        };
        const std::size_t MoofSize = Build(0).size();
        ByteVec Payload;
        for (const ByteVec& F : Frames) {
            Payload.insert(Payload.end(), F.begin(), F.end());
        }
        return Join({Build(static_cast<std::int32_t>(MoofSize + 8) + S.DataOffsetSkew), Box("mdat", Payload)});
    }

    /** ftyp + moov + sidx + (moof + mdat) x N: the shape of a YouTube Music itag 140/141 stream. */
    ByteVec MakeFragmented(const Spec& S) {
        std::vector<ByteVec> Frames = S.Frames;
        if (Frames.empty()) {
            for (int I = 0; I < S.Fragments * S.FramesPerFragment; ++I) {
                Frames.emplace_back(200, static_cast<std::uint8_t>(I));
            }
        }
        const std::size_t PerFragment = (Frames.size() + static_cast<std::size_t>(S.Fragments) - 1) / static_cast<std::size_t>(S.Fragments);
        std::vector<ByteVec> Fragments;
        std::uint64_t Time = 0;
        for (std::size_t Start = 0; Start < Frames.size(); Start += PerFragment) {
            const std::vector<ByteVec> Slice(Frames.begin() + static_cast<std::ptrdiff_t>(Start),
                                             Frames.begin() + static_cast<std::ptrdiff_t>(std::min(Frames.size(), Start + PerFragment)));
            Fragments.push_back(Fragment(S, static_cast<std::uint32_t>(Fragments.size() + 1), Slice, Time));
            Time += Slice.size() * 1024;
        }
        ByteVec Sidx;
        if (S.bWithSidx) {
            ByteVec Body;
            Put32(Body, S.TrackId);
            Put32(Body, 44100);
            Put32(Body, 0); // earliest_presentation_time
            Put32(Body, 0); // first_offset
            Put16(Body, 0);
            Put16(Body, static_cast<std::uint32_t>(Fragments.size()));
            for (const ByteVec& F : Fragments) {
                Put32(Body, static_cast<std::uint32_t>(F.size()));
                Put32(Body, static_cast<std::uint32_t>(PerFragment * 1024));
                Put32(Body, 0x90000000u);
            }
            Sidx = FullBox("sidx", 0, 0, Body);
        }
        ByteVec Out = Join({Box("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0, 'i', 's', 'o', '6', 'm', 'p', '4', '1'}), Moov(S), Sidx});
        for (const ByteVec& F : Fragments) {
            Out.insert(Out.end(), F.begin(), F.end());
        }
        return Out;
    }

    std::shared_ptr<MemorySource> Memory(ByteVec Bytes) { return std::make_shared<MemorySource>(std::move(Bytes)); }

    /** Reads the whole gated file in 64 KiB pieces, as a decoder would. */
    Result<void> ReadAll(IByteSource& Source) {
        std::vector<std::byte> Buffer(64 * 1024);
        std::uint64_t Offset = 0;
        while (true) {
            Result<std::size_t> Got = Source.ReadAt(Offset, Buffer);
            if (!Got) {
                return std::unexpected(Got.error());
            }
            if (*Got == 0) {
                return {};
            }
            Offset += *Got;
        }
    }

    /** Asserts the file is refused when opened, with a DecodeError. */
    void ExpectRejected(ByteVec Bytes, const char* Why) {
        Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Memory(std::move(Bytes)));
        ASSERT_FALSE(Gate) << Why << ": the gate let it through";
        EXPECT_EQ(Gate.error().Code, ErrorCode::DecodeError) << Why;
    }

    /** Asserts the header is accepted but reading the fragments fails (lazy fragment checks). */
    void ExpectFragmentsRejected(ByteVec Bytes, const char* Why) {
        Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Memory(std::move(Bytes)));
        ASSERT_TRUE(Gate) << Why << ": " << Gate.error().ToString();
        Result<void> Read = ReadAll(**Gate);
        ASSERT_FALSE(Read) << Why << ": fragment reached the decoder";
        EXPECT_EQ(Read.error().Code, ErrorCode::DecodeError);
    }

    /** Patches the 32-bit size of the first box of Type found at or after From. */
    std::size_t FindType(const ByteVec& Bytes, const char* Type, std::size_t From = 0) {
        for (std::size_t I = From + 4; I + 4 <= Bytes.size(); ++I) {
            if (std::memcmp(&Bytes[I], Type, 4) == 0) {
                return I - 4;
            }
        }
        return Bytes.size();
    }
    void SetSize(ByteVec& Bytes, std::size_t At, std::uint32_t Size) {
        for (int I = 0; I < 4; ++I) {
            Bytes[At + static_cast<std::size_t>(I)] = static_cast<std::uint8_t>(Size >> (24 - 8 * I));
        }
    }

    std::filesystem::path EncodedSine() {
        static const std::filesystem::path Path = [] {
            auto P = std::filesystem::temp_directory_path() / "ytm-audio-tests" / "gate_sine_440_880.m4a";
            std::filesystem::create_directories(P.parent_path());
            Testing::WriteSineM4a(P, 5.0, 440.0, 880.0);
            return P;
        }();
        return Path;
    }

    /** The raw AAC frames of the Media Foundation-encoded test file (MF reads them, undecoded). */
    std::vector<ByteVec> EncodedFrames() {
        using Microsoft::WRL::ComPtr;
        std::vector<ByteVec> Frames;
        ComPtr<IMFSourceReader> Reader;
        if (FAILED(MFCreateSourceReaderFromURL(EncodedSine().c_str(), nullptr, &Reader))) {
            return Frames;
        }
        while (true) {
            DWORD Flags = 0;
            ComPtr<IMFSample> Sample;
            if (FAILED(Reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, nullptr, &Flags, nullptr, &Sample)) ||
                (Flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                break;
            }
            if (!Sample) {
                continue;
            }
            ComPtr<IMFMediaBuffer> Buffer;
            Sample->ConvertToContiguousBuffer(&Buffer);
            BYTE* Data = nullptr;
            DWORD Length = 0;
            Buffer->Lock(&Data, nullptr, &Length);
            Frames.emplace_back(Data, Data + Length);
            Buffer->Unlock();
        }
        return Frames;
    }

    std::filesystem::path WriteTemp(const char* Name, const ByteVec& Bytes) {
        const auto P = std::filesystem::temp_directory_path() / "ytm-audio-tests" / Name;
        std::filesystem::create_directories(P.parent_path());
        std::ofstream File(P, std::ios::binary | std::ios::trunc);
        File.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        return P;
    }
} // namespace

// --- Accepted files -------------------------------------------------------------------------

TEST(Mp4Validator, AcceptsAYouTubeShapedFragmentedFile) {
    auto Source = Memory(MakeFragmented({}));
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Source);
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    const Mp4AudioTrack& Track = (*Gate)->GetTrack();
    EXPECT_EQ(Track.TrackId, 1u);
    EXPECT_EQ(Track.Timescale, 44100u);
    EXPECT_EQ(Track.SampleRate, 44100u);
    EXPECT_EQ(Track.Channels, 2u);
    EXPECT_EQ(Track.AudioObjectType, 2);
    EXPECT_TRUE(Track.bFragmented);
    EXPECT_TRUE(Track.bIndexed);
    EXPECT_TRUE(ReadAll(**Gate));
}

TEST(Mp4Validator, OpenReadsOnlyTheHeaderAndFragmentsAreCheckedWhenReached) {
    // Track start must not pull the whole stream through the range fetcher.
    const ByteVec Bytes = MakeFragmented({});
    const std::size_t FirstMoof = FindType(Bytes, "moof");
    auto Source = Memory(Bytes);
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(Source);
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    EXPECT_LE(Source->HighestRead.load(), FirstMoof) << "Open read past the header";

    // Corrupt only the last fragment: the first ones still read, the last one fails.
    Spec Bad;
    ByteVec Broken = MakeFragmented(Bad);
    const std::size_t LastMoof = [&] {
        std::size_t At = FindType(Broken, "moof");
        for (std::size_t Next = At; Next < Broken.size(); Next = FindType(Broken, "moof", Next + 8)) {
            At = Next;
        }
        return At;
    }();
    const std::size_t Tfhd = FindType(Broken, "tfhd", LastMoof);
    Broken[Tfhd + 12 + 3] = 7; // track_ID 7
    auto BrokenSource = Memory(Broken);
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate2 = Mp4ValidatingSource::Open(BrokenSource);
    ASSERT_TRUE(Gate2) << Gate2.error().ToString();
    std::vector<std::byte> Head(LastMoof - FirstMoof);
    EXPECT_TRUE((*Gate2)->ReadAt(FirstMoof, Head)) << "intact fragments must play";
    std::vector<std::byte> Tail(64);
    Result<std::size_t> Bad2 = (*Gate2)->ReadAt(LastMoof, Tail);
    ASSERT_FALSE(Bad2);
    EXPECT_EQ(Bad2.error().Code, ErrorCode::DecodeError);
    EXPECT_FALSE((*Gate2)->ReadAt(0, Tail)) << "a rejection is sticky";
}

TEST(Mp4Validator, AcceptsHeAacV1LikeItag139) {
    Spec S;
    S.AudioObjectType = 5;
    S.FrequencyIndex = 6; // 24 kHz core, 48 kHz with SBR
    auto Gate = Mp4ValidatingSource::Open(Memory(MakeFragmented(S)));
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    EXPECT_EQ((*Gate)->GetTrack().AudioObjectType, 5);
}

TEST(Mp4Validator, AcceptsUnindexedFragmentsAndValidatesThemUpFront) {
    Spec S;
    S.bWithSidx = false;
    auto Gate = Mp4ValidatingSource::Open(Memory(MakeFragmented(S)));
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    EXPECT_FALSE((*Gate)->GetTrack().bIndexed);
    S.FragmentTrackId = 9;
    ExpectRejected(MakeFragmented(S), "unindexed fragment for another track");
}

TEST(Mp4Validator, AcceptsTheMediaFoundationEncodedFileAndItStillDecodes) {
    auto Gate = Mp4ValidatingSource::Open(std::make_shared<FileByteSource>(EncodedSine()));
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    EXPECT_FALSE((*Gate)->GetTrack().bFragmented);
    EXPECT_EQ((*Gate)->GetTrack().AudioObjectType, 2);
    EXPECT_EQ((*Gate)->GetTrack().Channels, 2u);

    auto Decoder = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(EncodedSine()));
    ASSERT_TRUE(Decoder) << Decoder.error().ToString();
    std::vector<float> Pcm;
    std::size_t Frames = 0;
    while (true) {
        auto Got = (*Decoder)->DecodeNext(Pcm);
        ASSERT_TRUE(Got) << Got.error().ToString();
        if (*Got == 0) { break; }
        Frames += *Got;
    }
    EXPECT_NEAR(static_cast<double>(Frames) / 44100.0, 5.0, 0.06);
}

TEST(Mp4Validator, RepackagedYouTubeShapedStreamDecodesAndSeeksThroughTheGate) {
    // Real AAC frames, repackaged like a YouTube DASH stream (sidx + fragments + edit list):
    // the whole path (gate, edit-list mask, in-box MPEG-4 source and AAC decoder) must play it.
    Spec S;
    S.Frames = EncodedFrames();
    ASSERT_GT(S.Frames.size(), 200u);
    S.Fragments = 5;
    S.bWithEdts = true;
    S.EditMediaTime = 1024;
    const auto Path = WriteTemp("gate_fragmented.m4a", MakeFragmented(S));
    auto Decoder = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(Path));
    ASSERT_TRUE(Decoder) << Decoder.error().ToString();
    EXPECT_EQ((*Decoder)->GetFormat().SampleRate, 44100u);
    std::vector<float> Pcm;
    std::size_t Frames = 0;
    while (true) {
        auto Got = (*Decoder)->DecodeNext(Pcm);
        ASSERT_TRUE(Got) << Got.error().ToString();
        if (*Got == 0) { break; }
        Frames += *Got;
    }
    EXPECT_NEAR(static_cast<double>(Frames) / 44100.0, static_cast<double>(S.Frames.size() * 1024 - 1024) / 44100.0, 0.05);
    EXPECT_NEAR(Testing::EstimateFrequency(Pcm, 0, 2, 44100.0), 440.0, 6.0);
    ASSERT_TRUE((*Decoder)->Seek(3000ms));
    std::vector<float> After;
    EXPECT_GT((*Decoder)->DecodeNext(After).value_or(0), 0u) << "seek into a later fragment";
}

// --- Box structure ---------------------------------------------------------------------------

TEST(Mp4Validator, RejectsBoxesLargerThanTheFileOrTheirParent) {
    ByteVec Oversize = MakeFragmented({});
    SetSize(Oversize, FindType(Oversize, "moov"), 0x7FFF0000u);
    ExpectRejected(Oversize, "moov larger than the file");

    ByteVec ChildTooBig = MakeFragmented({});
    const std::size_t Trak = FindType(ChildTooBig, "trak");
    SetSize(ChildTooBig, Trak, 0x00100000u);
    ExpectRejected(ChildTooBig, "trak larger than moov");

    ByteVec StsdTooBig = MakeFragmented({});
    SetSize(StsdTooBig, FindType(StsdTooBig, "mp4a"), 5000);
    ExpectRejected(StsdTooBig, "sample entry larger than stsd");

    ByteVec HugeMoov = Join({Box("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0}), Box("moov", ByteVec(5 * 1024 * 1024, 0))});
    ExpectRejected(HugeMoov, "moov over the 4 MiB cap");
}

TEST(Mp4Validator, RejectsSizeZeroAndSizeOneAbuse) {
    ByteVec NestedZero = MakeFragmented({});
    SetSize(NestedZero, FindType(NestedZero, "mdia"), 0);
    ExpectRejected(NestedZero, "nested size 0");

    ByteVec NestedOne = MakeFragmented({});
    SetSize(NestedOne, FindType(NestedOne, "mdia"), 1);
    ExpectRejected(NestedOne, "nested 64-bit size");

    ByteVec TopZero = MakeFragmented({});
    SetSize(TopZero, FindType(TopZero, "moov"), 0);
    ExpectRejected(TopZero, "top-level size 0");

    ByteVec LargeMdat = Join({MakeFragmented({}), ByteVec{0, 0, 0, 1, 'm', 'd', 'a', 't'}});
    Put64(LargeMdat, 0xFFFF'FFFF'FFFF'0000ull);
    ExpectFragmentsRejected(LargeMdat, "64-bit mdat size past the end of the file");

    ByteVec LargeMoov = Join({Box("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0}), ByteVec{0, 0, 0, 1, 'm', 'o', 'o', 'v'}});
    Put64(LargeMoov, 24);
    ExpectRejected(LargeMoov, "64-bit size on moov");
}

TEST(Mp4Validator, RejectsDepthAndBoxCountBombs) {
    // Nesting where we descend: rejected by structure long before any recursion limit.
    ByteVec Nested = Box("stbl", {});
    for (int I = 0; I < 2000; ++I) {
        Nested = Box("stbl", Nested);
    }
    Spec Deep;
    Deep.MoovExtra = Box("trak", Nested);
    ExpectRejected(MakeFragmented(Deep), "nested-box bomb");

    ByteVec ManyBoxes;
    for (int I = 0; I < 5000; ++I) {
        const ByteVec Free = Box("free", {});
        ManyBoxes.insert(ManyBoxes.end(), Free.begin(), Free.end());
    }
    Spec Many;
    Many.MoovExtra = ManyBoxes;
    ExpectRejected(MakeFragmented(Many), "box-count bomb inside moov");

    ByteVec TopLevel = Join({Box("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0})});
    for (int I = 0; I < 200'001; ++I) {
        const ByteVec Free = Box("free", {});
        TopLevel.insert(TopLevel.end(), Free.begin(), Free.end());
    }
    ExpectRejected(TopLevel, "top-level box-count bomb");

    // A deep tree in metadata is bounded by moov's size, never parsed by us, and hidden from
    // Media Foundation (shown as `free`).
    ByteVec Meta = Box("udta", {});
    for (int I = 0; I < 2000; ++I) {
        Meta = Box("udta", Meta);
    }
    Spec Hidden;
    Hidden.MoovExtra = Meta;
    const ByteVec Bytes = MakeFragmented(Hidden);
    auto Gate = Mp4ValidatingSource::Open(Memory(Bytes));
    ASSERT_TRUE(Gate) << Gate.error().ToString();
    const std::size_t Udta = FindType(Bytes, "udta");
    const auto& Offsets = (*Gate)->GetHiddenTypeOffsets();
    EXPECT_NE(std::find(Offsets.begin(), Offsets.end(), Udta + 4), Offsets.end()) << "udta must be hidden from Media Foundation";
}

TEST(Mp4Validator, RejectsSampleTableCountsLargerThanTheirBox) {
    Spec Stsz;
    Stsz.StszCountOverride = 1'000'000;
    ExpectRejected(MakeFragmented(Stsz), "stsz count larger than the box");

    Spec Trun;
    Trun.TrunCountOverride = 100'000;
    ExpectFragmentsRejected(MakeFragmented(Trun), "trun count larger than the box");

    Spec Outside;
    Outside.DataOffsetSkew = 64;
    ExpectFragmentsRejected(MakeFragmented(Outside), "samples outside their mdat");

    Spec Huge;
    Huge.Frames = {ByteVec(20'000, 1)};
    Huge.Fragments = 1;
    ExpectFragmentsRejected(MakeFragmented(Huge), "a 20 KB 'AAC frame'");
}

TEST(Mp4Validator, RejectsAnythingButOneAudioTrack) {
    Spec Two;
    Two.Tracks = 2;
    ExpectRejected(MakeFragmented(Two), "two tracks");

    Spec Video;
    Video.Handler = "vide";
    ExpectRejected(MakeFragmented(Video), "video track");

    Spec Other;
    Other.FragmentTrackId = 2;
    ExpectFragmentsRejected(MakeFragmented(Other), "fragment of a track the moov doesn't have");
}

// --- Codec whitelist -------------------------------------------------------------------------

TEST(Mp4Validator, RejectsCodecsOtherThanAac) {
    for (const char* Codec : {"Opus", "ac-3", "ec-3", "enca", "alac", ".mp3", "fLaC"}) {
        Spec S;
        S.Codec = Codec;
        ExpectRejected(MakeFragmented(S), Codec);
    }
    Spec Mp3;
    Mp3.ObjectTypeIndication = 0x6B; // MPEG-1 audio (MP3) in mp4a
    ExpectRejected(MakeFragmented(Mp3), "mp4a with OTI 0x6B");
    Spec Mpeg2Aac;
    Mpeg2Aac.ObjectTypeIndication = 0x67;
    ExpectRejected(MakeFragmented(Mpeg2Aac), "mp4a with OTI 0x67");
}

TEST(Mp4Validator, RejectsAacProfilesYouTubeDoesNotServe) {
    for (const std::uint32_t ObjectType : {1u /*Main*/, 3u /*SSR*/, 4u /*LTP*/, 29u /*HE-AAC v2 (PS)*/, 23u /*LD*/, 39u /*ELD*/}) {
        Spec S;
        S.AudioObjectType = ObjectType;
        ExpectRejected(MakeFragmented(S), ("audioObjectType " + std::to_string(ObjectType)).c_str());
    }
    Spec Reserved;
    Reserved.FrequencyIndex = 13;
    ExpectRejected(MakeFragmented(Reserved), "reserved sampling frequency index");
}

TEST(Mp4Validator, RejectsAbsurdChannelCounts) {
    Spec Entry;
    Entry.EntryChannels = 6;
    ExpectRejected(MakeFragmented(Entry), "mp4a channelcount 6");
    Spec EntryZero;
    EntryZero.EntryChannels = 0;
    ExpectRejected(MakeFragmented(EntryZero), "mp4a channelcount 0");
    for (const std::uint32_t Config : {0u, 3u, 7u, 15u}) {
        Spec S;
        S.ChannelConfig = Config;
        ExpectRejected(MakeFragmented(S), ("channel configuration " + std::to_string(Config)).c_str());
    }
}

// --- Layout ----------------------------------------------------------------------------------

TEST(Mp4Validator, RejectsUnexpectedTopLevelLayout) {
    const ByteVec Good = MakeFragmented({});
    ExpectRejected(ByteVec(Good.begin() + static_cast<std::ptrdiff_t>(FindType(Good, "moov")), Good.end()), "no ftyp first");
    ExpectFragmentsRejected(Join({Good, Box("mfra", ByteVec(8, 0))}), "mfra (unparsed random-access index)");

    ByteVec Unknown = Good;
    const std::size_t Sidx = FindType(Unknown, "sidx");
    std::memcpy(&Unknown[Sidx + 4], "xyzw", 4);
    ExpectRejected(Unknown, "unknown top-level box");

    ByteVec Hierarchical = Good;
    const std::size_t Ref = FindType(Hierarchical, "sidx") + 8 + 24;
    Hierarchical[Ref] |= 0x80;
    ExpectRejected(Hierarchical, "hierarchical sidx");

    ByteVec PastEnd = Good;
    const std::size_t FirstRef = FindType(PastEnd, "sidx") + 8 + 24;
    SetSize(PastEnd, FirstRef, 0x10000000u);
    ExpectRejected(PastEnd, "sidx segment past the end of the file");

    Spec NoMoovSamples;
    NoMoovSamples.bWithSidx = false;
    ByteVec TwoMoov = MakeFragmented(NoMoovSamples);
    const std::size_t MoovAt = FindType(TwoMoov, "moov");
    const ByteVec MoovCopy(TwoMoov.begin() + static_cast<std::ptrdiff_t>(MoovAt),
                           TwoMoov.begin() + static_cast<std::ptrdiff_t>(MoovAt + ((std::size_t{TwoMoov[MoovAt]} << 24) | (std::size_t{TwoMoov[MoovAt + 1]} << 16) |
                                                                                   (std::size_t{TwoMoov[MoovAt + 2]} << 8) | TwoMoov[MoovAt + 3])));
    TwoMoov.insert(TwoMoov.begin() + static_cast<std::ptrdiff_t>(MoovAt), MoovCopy.begin(), MoovCopy.end());
    ExpectRejected(TwoMoov, "two moov boxes");
}

TEST(Mp4Validator, TruncatedFilesAreErrorsNotCrashes) {
    const ByteVec Good = MakeFragmented({});
    for (std::size_t Length = 0; Length < Good.size(); Length += 7) {
        auto Gate = Mp4ValidatingSource::Open(Memory(ByteVec(Good.begin(), Good.begin() + static_cast<std::ptrdiff_t>(Length))));
        if (Gate) {
            (void)ReadAll(**Gate); // may fail, must not crash
        } else {
            EXPECT_EQ(Gate.error().Code, ErrorCode::DecodeError);
        }
    }
}

TEST(Mp4Validator, TheDecoderRefusesRejectedFilesBeforeMediaFoundation) {
    Spec Two;
    Two.Tracks = 2;
    const auto Path = WriteTemp("gate_two_tracks.m4a", MakeFragmented(Two));
    auto Decoder = CreateMediaFoundationDecoder(std::make_shared<FileByteSource>(Path));
    ASSERT_FALSE(Decoder);
    EXPECT_EQ(Decoder.error().Code, ErrorCode::DecodeError);
    EXPECT_NE(Decoder.error().Message.find("MP4 rejected"), std::string::npos) << Decoder.error().Message;
}
