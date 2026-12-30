#pragma once
// Builds synthetic MP4/AAC files in memory for the MP4 tests: the shape of a YouTube Music
// itag 140/141 stream (ftyp + moov + sidx + moof/mdat pairs), with knobs that break it in
// specific ways. Portable (no Windows or Android API), so the parser tests run on every platform.
// Shared by Mp4ValidatorTests, Mp4SampleReaderTests and the Android decoder tests.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "engine/Public/Audio/ByteSource.h"

namespace unsignedhx::Testing::Mp4 {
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

    inline void Put16(ByteVec& B, std::uint32_t V) {
        B.push_back(static_cast<std::uint8_t>(V >> 8));
        B.push_back(static_cast<std::uint8_t>(V));
    }
    inline void Put32(ByteVec& B, std::uint32_t V) {
        for (int Shift = 24; Shift >= 0; Shift -= 8) {
            B.push_back(static_cast<std::uint8_t>(V >> Shift));
        }
    }
    inline void Put64(ByteVec& B, std::uint64_t V) {
        Put32(B, static_cast<std::uint32_t>(V >> 32));
        Put32(B, static_cast<std::uint32_t>(V));
    }
    inline void Zero(ByteVec& B, std::size_t N) { B.insert(B.end(), N, 0); }
    inline ByteVec Box(const char* Type, const ByteVec& Body) {
        ByteVec B;
        Put32(B, static_cast<std::uint32_t>(Body.size() + 8));
        B.insert(B.end(), Type, Type + 4);
        B.insert(B.end(), Body.begin(), Body.end());
        return B;
    }
    /** Version/flags header followed by Body. */
    inline ByteVec FullBox(const char* Type, std::uint8_t Version, std::uint32_t Flags, const ByteVec& Body) {
        ByteVec B{Version, static_cast<std::uint8_t>(Flags >> 16), static_cast<std::uint8_t>(Flags >> 8), static_cast<std::uint8_t>(Flags)};
        B.insert(B.end(), Body.begin(), Body.end());
        return Box(Type, B);
    }
    inline ByteVec Join(std::initializer_list<ByteVec> Parts) {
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
        /** Writes mvex/trex (a fragmented file); false for a file with its samples in moov. */
        bool bWithMvex = true;
        /** Replaces the empty stts/stsc/stsz/stco boxes inside stbl (non-fragmented files). */
        ByteVec StblTables;
    };

    inline ByteVec AudioSpecificConfig(const Spec& S) {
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

    inline ByteVec Descriptor(std::uint8_t Tag, const ByteVec& Body) {
        ByteVec B{Tag, static_cast<std::uint8_t>(Body.size())};
        B.insert(B.end(), Body.begin(), Body.end());
        return B;
    }

    inline ByteVec Esds(const Spec& S) {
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

    inline ByteVec SampleEntry(const Spec& S) {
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

    inline ByteVec Trak(const Spec& S, std::uint32_t TrackId) {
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
        const ByteVec Tables = S.StblTables.empty()
                                   ? Join({FullBox("stts", 0, 0, Empty), FullBox("stsc", 0, 0, Empty), FullBox("stsz", 0, 0, Stsz), FullBox("stco", 0, 0, Empty)})
                                   : S.StblTables;
        const ByteVec Stbl = Box("stbl", Join({FullBox("stsd", 0, 0, Join({StsdBody, SampleEntry(S)})), Tables}));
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

    inline ByteVec Moov(const Spec& S) {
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
        const ByteVec Mvex = S.bWithMvex ? Box("mvex", FullBox("trex", 0, 0, Trex)) : ByteVec{};
        return Box("moov", Join({FullBox("mvhd", 0, 0, Mvhd), Traks, Mvex, S.MoovExtra}));
    }

    inline ByteVec Fragment(const Spec& S, std::uint32_t Sequence, const std::vector<ByteVec>& Frames, std::uint64_t BaseTime) {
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

    /** The frames MakeFragmented / MakeNonFragmented write: S.Frames, or synthetic 200-byte ones. */
    inline std::vector<ByteVec> FramesOf(const Spec& S) {
        std::vector<ByteVec> Frames = S.Frames;
        if (Frames.empty()) {
            for (int I = 0; I < S.Fragments * S.FramesPerFragment; ++I) {
                Frames.emplace_back(200, static_cast<std::uint8_t>(I));
            }
        }
        return Frames;
    }

    /** ftyp + moov + sidx + (moof + mdat) x N: the shape of a YouTube Music itag 140/141 stream. */
    inline ByteVec MakeFragmented(const Spec& S) {
        const std::vector<ByteVec> Frames = FramesOf(S);
        const std::size_t PerFragment = (Frames.size() + static_cast<std::size_t>(S.Fragments) - 1) / static_cast<std::size_t>(S.Fragments);
        std::vector<ByteVec> Fragments;
        std::vector<std::size_t> FrameCounts;
        std::uint64_t Time = 0;
        for (std::size_t Start = 0; Start < Frames.size(); Start += PerFragment) {
            const std::vector<ByteVec> Slice(Frames.begin() + static_cast<std::ptrdiff_t>(Start),
                                             Frames.begin() + static_cast<std::ptrdiff_t>(std::min(Frames.size(), Start + PerFragment)));
            Fragments.push_back(Fragment(S, static_cast<std::uint32_t>(Fragments.size() + 1), Slice, Time));
            FrameCounts.push_back(Slice.size());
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
            for (std::size_t I = 0; I < Fragments.size(); ++I) {
                Put32(Body, static_cast<std::uint32_t>(Fragments[I].size()));
                Put32(Body, static_cast<std::uint32_t>(FrameCounts[I] * 1024)); // the last fragment may be short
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

    inline std::shared_ptr<MemorySource> Memory(ByteVec Bytes) { return std::make_shared<MemorySource>(std::move(Bytes)); }

    /** Patches the 32-bit size of the first box of Type found at or after From. */
    inline std::size_t FindType(const ByteVec& Bytes, const char* Type, std::size_t From = 0) {
        for (std::size_t I = From + 4; I + 4 <= Bytes.size(); ++I) {
            if (std::memcmp(&Bytes[I], Type, 4) == 0) {
                return I - 4;
            }
        }
        return Bytes.size();
    }
    inline void SetSize(ByteVec& Bytes, std::size_t At, std::uint32_t Size) {
        for (int I = 0; I < 4; ++I) {
            Bytes[At + static_cast<std::size_t>(I)] = static_cast<std::uint8_t>(Size >> (24 - 8 * I));
        }
    }

    /**
     * ftyp + moov (with stts/stsc/stsz/stco, no mvex) + one mdat: a classic progressive MP4,
     * with S.FramesPerFragment frames per chunk.
     */
    inline ByteVec MakeNonFragmented(Spec S) {
        const std::vector<ByteVec> Frames = FramesOf(S);
        const ByteVec Ftyp = Box("ftyp", {'M', '4', 'A', ' ', 0, 0, 0, 0, 'M', '4', 'A', ' ', 'i', 's', 'o', 'm'});
        const std::size_t PerChunk = static_cast<std::size_t>(std::max(1, S.FramesPerFragment));
        const std::size_t Chunks = (Frames.size() + PerChunk - 1) / PerChunk;
        auto Tables = [&](std::uint64_t PayloadStart) {
            ByteVec Stts;
            Put32(Stts, 1);
            Put32(Stts, static_cast<std::uint32_t>(Frames.size()));
            Put32(Stts, 1024);
            ByteVec Stsc;
            Put32(Stsc, 1);
            Put32(Stsc, 1);
            Put32(Stsc, static_cast<std::uint32_t>(std::min(PerChunk, Frames.size())));
            Put32(Stsc, 1);
            if (Chunks > 1 && Frames.size() % PerChunk != 0) { // a short last chunk needs its own entry
                SetSize(Stsc, 0, 2);
                Put32(Stsc, static_cast<std::uint32_t>(Chunks));
                Put32(Stsc, static_cast<std::uint32_t>(Frames.size() % PerChunk));
                Put32(Stsc, 1);
            }
            ByteVec Stsz;
            Put32(Stsz, 0);
            Put32(Stsz, static_cast<std::uint32_t>(Frames.size()));
            for (const ByteVec& F : Frames) {
                Put32(Stsz, static_cast<std::uint32_t>(F.size()));
            }
            ByteVec Stco;
            Put32(Stco, static_cast<std::uint32_t>(Chunks));
            std::uint64_t At = PayloadStart;
            for (std::size_t I = 0; I < Frames.size(); ++I) {
                if (I % PerChunk == 0) {
                    Put32(Stco, static_cast<std::uint32_t>(At));
                }
                At += Frames[I].size();
            }
            return Join({FullBox("stts", 0, 0, Stts), FullBox("stsc", 0, 0, Stsc), FullBox("stsz", 0, 0, Stsz), FullBox("stco", 0, 0, Stco)});
        };
        S.bWithMvex = false;
        S.StblTables = Tables(0);
        const std::size_t MoovSize = Moov(S).size(); // offsets are fixed-width, so the size is final
        S.StblTables = Tables(Ftyp.size() + MoovSize + 8);
        ByteVec Payload;
        for (const ByteVec& F : Frames) {
            Payload.insert(Payload.end(), F.begin(), F.end());
        }
        return Join({Ftyp, Moov(S), Box("mdat", Payload)});
    }
} // namespace unsignedhx::Testing::Mp4
