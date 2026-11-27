#include "engine/Public/Audio/Mp4Validator.h"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Read-only view of the bytes of one header box (moov, moof, sidx). */
    using Bytes = std::span<const std::uint8_t>;

    /** Packs a four-character code. */
    constexpr std::uint32_t Fcc(const char (&Code)[5]) {
        return (std::uint32_t{static_cast<std::uint8_t>(Code[0])} << 24) | (std::uint32_t{static_cast<std::uint8_t>(Code[1])} << 16) |
               (std::uint32_t{static_cast<std::uint8_t>(Code[2])} << 8) | std::uint32_t{static_cast<std::uint8_t>(Code[3])};
    }

    /** Big-endian readers; callers bounds-check first. */
    std::uint16_t Be16(const std::uint8_t* P) { return static_cast<std::uint16_t>((P[0] << 8) | P[1]); }
    /** @copydoc Be16 */
    std::uint32_t Be24(const std::uint8_t* P) { return (std::uint32_t{P[0]} << 16) | (std::uint32_t{P[1]} << 8) | std::uint32_t{P[2]}; }
    /** @copydoc Be16 */
    std::uint32_t Be32(const std::uint8_t* P) {
        return (std::uint32_t{P[0]} << 24) | (std::uint32_t{P[1]} << 16) | (std::uint32_t{P[2]} << 8) | std::uint32_t{P[3]};
    }
    /** @copydoc Be16 */
    std::uint64_t Be64(const std::uint8_t* P) { return (std::uint64_t{Be32(P)} << 32) | Be32(P + 4); }

    /** A four-character code made printable for the log (hostile bytes become '?'). */
    std::string FccText(const std::uint32_t Type) {
        std::string Out(4, '?');
        for (int Index = 0; Index < 4; ++Index) {
            const auto C = static_cast<char>((Type >> (24 - 8 * Index)) & 0xFF);
            if (C >= 0x20 && C <= 0x7E) {
                Out[static_cast<std::size_t>(Index)] = C;
            }
        }
        return Out;
    }

    /** The rejection: one log line (no URL, the rule only) and a DecodeError the player already handles. */
    std::unexpected<Error> Reject(const std::string_view Rule) {
        YTM_LOG(LogAudio, Warning, "MP4 rejected before Media Foundation: {}", Rule);
        return MakeError(ErrorCode::DecodeError, std::format("MP4 rejected: {}", Rule));
    }

    /** One box inside a header buffer: offsets relative to the buffer. */
    struct Box {
        /** Four-character type. */
        std::uint32_t Type = 0;
        /** First byte of the size field. */
        std::size_t Start = 0;
        /** First byte after the header. */
        std::size_t Body = 0;
        /** One past the last byte. */
        std::size_t End = 0;

        /** Body length in bytes. */
        std::size_t BodySize() const { return End - Body; }
    };

    /** Reads exactly Out.size() bytes at Offset (sources may return short reads). */
    Result<void> ReadExact(IByteSource& Source, std::uint64_t Offset, std::span<std::uint8_t> Out) {
        std::size_t Done = 0;
        while (Done < Out.size()) {
            Result<std::size_t> Got = Source.ReadAt(Offset + Done, std::as_writable_bytes(Out.subspan(Done)));
            if (!Got) {
                return std::unexpected(Got.error());
            }
            if (*Got == 0) {
                return Reject("file shorter than its boxes say");
            }
            Done += *Got;
        }
        return {};
    }

    /** A top-level box, absolute offsets. */
    struct TopBox {
        /** Four-character type. */
        std::uint32_t Type = 0;
        /** Absolute offset of the size field. */
        std::uint64_t Start = 0;
        /** Absolute offset of the body. */
        std::uint64_t Body = 0;
        /** Absolute end (exclusive). */
        std::uint64_t End = 0;
    };

    /**
     * Reads one top-level box header at At; the box must end by Limit. A 64-bit size is only
     * accepted for media and padding boxes (the only ones that can legitimately pass 4 GB).
     */
    Result<TopBox> ReadTopBox(IByteSource& Source, const std::uint64_t At, const std::uint64_t Limit) {
        if (Limit - At < 8) {
            return Reject("trailing bytes too short for a box header");
        }
        std::array<std::uint8_t, 16> Head{};
        const std::size_t Want = Limit - At >= 16 ? 16 : 8;
        if (Result<void> Read = ReadExact(Source, At, std::span(Head.data(), Want)); !Read) {
            return std::unexpected(Read.error());
        }
        TopBox Out{Be32(Head.data() + 4), At, At + 8, 0};
        std::uint64_t Size = Be32(Head.data());
        if (Size == 0) {
            return Reject("box size 0 (to end of file) is not accepted");
        }
        if (Size == 1) {
            if (Want < 16) {
                return Reject("truncated 64-bit box size");
            }
            if (Out.Type != Fcc("mdat") && Out.Type != Fcc("free") && Out.Type != Fcc("skip")) {
                return Reject(std::format("64-bit size on a '{}' box", FccText(Out.Type)));
            }
            Size = Be64(Head.data() + 8);
            Out.Body = At + 16;
        }
        if (Size < Out.Body - At) {
            return Reject("box smaller than its own header");
        }
        if (Size > Limit - At) {
            return Reject(std::format("'{}' box runs past its parent", FccText(Out.Type)));
        }
        if (Out.Type == Fcc("uuid")) {
            if (Size < Out.Body - At + 16) {
                return Reject("truncated uuid box");
            }
            Out.Body += 16;
        }
        Out.End = At + Size;
        return Out;
    }

    /** Reads a whole top-level box into memory (size already capped by the caller). */
    Result<std::vector<std::uint8_t>> ReadWhole(IByteSource& Source, const TopBox& Top) {
        std::vector<std::uint8_t> Buffer(static_cast<std::size_t>(Top.End - Top.Start));
        if (Result<void> Read = ReadExact(Source, Top.Start, Buffer); !Read) {
            return std::unexpected(Read.error());
        }
        return Buffer;
    }

    /**
     * Strict child walker for header boxes: children must tile the parent exactly, use 32-bit
     * sizes, and stay within the nesting depth and box budget.
     */
    class BoxWalker {
    public:
        /** @param InBuffer The header box's bytes. */
        explicit BoxWalker(const Bytes InBuffer) : Buffer(InBuffer) {}

        /** Children of [Begin, End) at Depth. */
        Result<std::vector<Box>> Children(std::size_t Begin, const std::size_t End, const int Depth) {
            if (Depth > Mp4Limits::MaxDepth) {
                return Reject("boxes nested too deep");
            }
            std::vector<Box> Out;
            while (Begin < End) {
                if (End - Begin < 8) {
                    return Reject("truncated box header");
                }
                const std::uint32_t Size = Be32(&Buffer[Begin]);
                const std::uint32_t Type = Be32(&Buffer[Begin + 4]);
                if (Size == 0 || Size == 1) {
                    return Reject(std::format("box size {} inside a header ('{}')", Size, FccText(Type)));
                }
                if (Size < 8 || Size > End - Begin) {
                    return Reject(std::format("'{}' box larger than its parent", FccText(Type)));
                }
                if (++BoxCount > Mp4Limits::MaxBoxesPerHeader) {
                    return Reject("too many boxes");
                }
                Box Child{Type, Begin, Begin + 8, Begin + Size};
                if (Type == Fcc("uuid")) {
                    if (Size < 24) {
                        return Reject("truncated uuid box");
                    }
                    Child.Body += 16;
                }
                Out.push_back(Child);
                Begin = Child.End;
            }
            return Out;
        }

        /** Children of a box's body. */
        Result<std::vector<Box>> Children(const Box& Parent, const int Depth) { return Children(Parent.Body, Parent.End, Depth); }

        /** The bytes. */
        Bytes Buffer;
        /** Boxes seen so far (capped). */
        int BoxCount = 0;
    };

    /** Counts children of one type. */
    std::size_t CountOf(const std::vector<Box>& Children, const std::uint32_t Type) {
        return static_cast<std::size_t>(std::count_if(Children.begin(), Children.end(), [&](const Box& B) { return B.Type == Type; }));
    }

    /** The single child of a type, or an error if there are zero or several. */
    Result<Box> ExactlyOne(const std::vector<Box>& Children, const std::uint32_t Type, const std::string_view Parent) {
        if (CountOf(Children, Type) != 1) {
            return Reject(std::format("'{}' needs exactly one '{}'", Parent, FccText(Type)));
        }
        return *std::find_if(Children.begin(), Children.end(), [&](const Box& B) { return B.Type == Type; });
    }

    /** At most one child of a type. */
    Result<std::optional<Box>> AtMostOne(const std::vector<Box>& Children, const std::uint32_t Type, const std::string_view Parent) {
        const std::size_t Count = CountOf(Children, Type);
        if (Count > 1) {
            return Reject(std::format("'{}' has {} '{}' boxes", Parent, Count, FccText(Type)));
        }
        if (Count == 0) {
            return std::optional<Box>{};
        }
        return std::optional<Box>{*std::find_if(Children.begin(), Children.end(), [&](const Box& B) { return B.Type == Type; })};
    }

    /** Every child type must be in Allowed. */
    Result<void> OnlyAllowed(const std::vector<Box>& Children, const std::initializer_list<std::uint32_t> Allowed, const std::string_view Parent) {
        for (const Box& Child : Children) {
            if (std::find(Allowed.begin(), Allowed.end(), Child.Type) == Allowed.end()) {
                return Reject(std::format("unexpected '{}' box in '{}'", FccText(Child.Type), Parent));
            }
        }
        return {};
    }

    /** A FullBox table: entry_count after version/flags, fixed-size entries, which must fit the box. */
    Result<std::uint32_t> TableCount(const Bytes Buffer, const Box& Table, const std::size_t Prefix, const std::size_t EntryBytes) {
        if (Table.BodySize() < Prefix + 4) {
            return Reject(std::format("truncated '{}'", FccText(Table.Type)));
        }
        const std::uint32_t Count = Be32(&Buffer[Table.Body + Prefix]);
        if (Count > Mp4Limits::MaxTableEntries) {
            return Reject(std::format("'{}' has {} entries", FccText(Table.Type), Count));
        }
        if (static_cast<std::uint64_t>(Count) * EntryBytes > Table.BodySize() - Prefix - 4) {
            return Reject(std::format("'{}' entry count {} is larger than the box", FccText(Table.Type), Count));
        }
        return Count;
    }

    /** MSB-first bit reader over the AudioSpecificConfig. */
    class BitReader {
    public:
        /** @param InData The config bytes. */
        explicit BitReader(const Bytes InData) : Data(InData) {}

        /** Next Count bits (≤ 24), or nullopt past the end. */
        std::optional<std::uint32_t> Read(const int Count) {
            std::uint32_t Value = 0;
            for (int Index = 0; Index < Count; ++Index) {
                if (Bit >= Data.size() * 8) {
                    return std::nullopt;
                }
                Value = (Value << 1) | ((Data[Bit / 8] >> (7 - Bit % 8)) & 1u);
                ++Bit;
            }
            return Value;
        }

    private:
        /** The bytes. */
        Bytes Data;
        /** Next bit index. */
        std::size_t Bit = 0;
    };

    /** samplingFrequencyIndex 0–12 (ISO/IEC 14496-3 Table 1.18). */
    constexpr std::array<std::uint32_t, 13> SampleRates = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

    /** Reads a sampling frequency (index or explicit 24-bit) and range-checks it. */
    Result<std::uint32_t> ReadSampleRate(BitReader& Reader) {
        const std::optional<std::uint32_t> Index = Reader.Read(4);
        if (!Index) {
            return Reject("truncated AudioSpecificConfig");
        }
        std::uint32_t Rate = 0;
        if (*Index == 15) {
            const std::optional<std::uint32_t> Explicit = Reader.Read(24);
            if (!Explicit) {
                return Reject("truncated AudioSpecificConfig");
            }
            Rate = *Explicit;
        } else if (*Index < SampleRates.size()) {
            Rate = SampleRates[*Index];
        } else {
            return Reject(std::format("reserved sampling frequency index {}", *Index));
        }
        if (Rate < Mp4Limits::MinSampleRate || Rate > Mp4Limits::MaxSampleRate) {
            return Reject(std::format("sample rate {} Hz out of range", Rate));
        }
        return Rate;
    }

    /** Reads an MPEG-4 descriptor header (tag + expandable size); returns the payload range. */
    Result<std::pair<std::size_t, std::size_t>> ReadDescriptor(const Bytes Buffer, std::size_t At, const std::size_t End, const std::uint8_t Tag) {
        if (At >= End || Buffer[At] != Tag) {
            return Reject(std::format("esds: expected descriptor tag 0x{:02x}", Tag));
        }
        ++At;
        std::size_t Size = 0;
        for (int Index = 0;; ++Index) {
            if (Index == 4 || At >= End) {
                return Reject("esds: bad descriptor size");
            }
            const std::uint8_t Byte = Buffer[At++];
            Size = (Size << 7) | (Byte & 0x7Fu);
            if ((Byte & 0x80u) == 0) {
                break;
            }
        }
        if (Size > End - At) {
            return Reject("esds: descriptor larger than the box");
        }
        return std::make_pair(At, At + Size);
    }

    /** What the moov validation keeps for the later checks. */
    struct MoovInfo {
        /** The admitted track. */
        Mp4AudioTrack Track;
        /** trex default_sample_size (fragments may rely on it). */
        std::uint32_t TrexDefaultSampleSize = 0;
        /** stsz fixed sample size (0 = per-sample sizes below). */
        std::uint32_t FixedSampleSize = 0;
        /** stsz sample_count. */
        std::uint32_t SampleCount = 0;
        /** stsz per-sample sizes. */
        std::vector<std::uint32_t> SampleSizes;
        /** stsc (first_chunk, samples_per_chunk). */
        std::vector<std::pair<std::uint32_t, std::uint32_t>> SampleToChunk;
        /** stco/co64 chunk offsets. */
        std::vector<std::uint64_t> ChunkOffsets;
        /** Absolute offsets of type fields to hide from Media Foundation (metadata boxes). */
        std::vector<std::uint64_t> HiddenTypeOffsets;
    };

    /** Validates a whole `moov` (Buffer = the box including its header; MoovStart = its file offset). */
    class MoovValidator {
    public:
        /** @param InBuffer moov bytes. @param InMoovStart absolute offset. @param InFileSize file size. */
        MoovValidator(const Bytes InBuffer, const std::uint64_t InMoovStart, const std::uint64_t InFileSize)
            : Walker(InBuffer), Buffer(InBuffer), MoovStart(InMoovStart), FileSize(InFileSize) {}

        /** Runs every rule. */
        Result<MoovInfo> Run() {
            Result<std::vector<Box>> Children = Walker.Children(8, Buffer.size(), 1);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("mvhd"), Fcc("trak"), Fcc("mvex"), Fcc("udta"), Fcc("meta"), Fcc("iods"), Fcc("free"), Fcc("skip"), Fcc("uuid")}, "moov"); !R) {
                return std::unexpected(R.error());
            }
            if (CountOf(*Children, Fcc("trak")) != 1) {
                return Reject(std::format("{} tracks (exactly one audio track is accepted)", CountOf(*Children, Fcc("trak"))));
            }
            Result<Box> Mvhd = ExactlyOne(*Children, Fcc("mvhd"), "moov");
            if (!Mvhd) {
                return std::unexpected(Mvhd.error());
            }
            if (Mvhd->BodySize() < 100) {
                return Reject("truncated mvhd");
            }
            Hide(*Children, {Fcc("udta"), Fcc("meta"), Fcc("iods"), Fcc("uuid")});
            if (Result<void> R = Trak(*ExactlyOne(*Children, Fcc("trak"), "moov")); !R) {
                return std::unexpected(R.error());
            }
            Result<std::optional<Box>> Mvex = AtMostOne(*Children, Fcc("mvex"), "moov");
            if (!Mvex) {
                return std::unexpected(Mvex.error());
            }
            if (*Mvex) {
                if (Result<void> R = MvexBox(**Mvex); !R) {
                    return std::unexpected(R.error());
                }
                Info.Track.bFragmented = true;
                if (Info.SampleCount != 0 || StsTotal != 0 || !Info.ChunkOffsets.empty()) {
                    return Reject("fragmented file with samples in moov");
                }
            } else {
                if (Info.SampleCount == 0 || StsTotal != Info.SampleCount) {
                    return Reject("stts and stsz disagree on the sample count");
                }
            }
            return std::move(Info);
        }

    private:
        /** Records the type-field offsets of metadata children so the decoder shows them as `free`. */
        void Hide(const std::vector<Box>& Children, const std::initializer_list<std::uint32_t> Types) {
            for (const Box& Child : Children) {
                if (std::find(Types.begin(), Types.end(), Child.Type) != Types.end()) {
                    Info.HiddenTypeOffsets.push_back(MoovStart + Child.Start + 4);
                }
            }
        }

        /** trak: tkhd, optional edts, mdia. */
        Result<void> Trak(const Box& TrakBox) {
            Result<std::vector<Box>> Children = Walker.Children(TrakBox, 2);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("tkhd"), Fcc("edts"), Fcc("mdia"), Fcc("udta"), Fcc("meta"), Fcc("free"), Fcc("skip")}, "trak"); !R) {
                return R;
            }
            Hide(*Children, {Fcc("udta"), Fcc("meta")});
            Result<Box> Tkhd = ExactlyOne(*Children, Fcc("tkhd"), "trak");
            if (!Tkhd) {
                return std::unexpected(Tkhd.error());
            }
            const std::uint8_t Version = Tkhd->BodySize() > 0 ? Buffer[Tkhd->Body] : 0;
            if (Tkhd->BodySize() < (Version == 1 ? 96u : 84u)) {
                return Reject("truncated tkhd");
            }
            Info.Track.TrackId = Be32(&Buffer[Tkhd->Body + (Version == 1 ? 20 : 12)]);
            if (Info.Track.TrackId == 0) {
                return Reject("track_ID 0");
            }
            Result<std::optional<Box>> Edts = AtMostOne(*Children, Fcc("edts"), "trak");
            if (!Edts) {
                return std::unexpected(Edts.error());
            }
            if (*Edts) {
                if (Result<void> R = EdtsBox(**Edts); !R) {
                    return R;
                }
            }
            Result<Box> Mdia = ExactlyOne(*Children, Fcc("mdia"), "trak");
            if (!Mdia) {
                return std::unexpected(Mdia.error());
            }
            return MdiaBox(*Mdia);
        }

        /** edts: exactly one elst with a bounded, fitting entry count. */
        Result<void> EdtsBox(const Box& EdtsB) {
            Result<std::vector<Box>> Children = Walker.Children(EdtsB, 3);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("elst")}, "edts"); !R) {
                return R;
            }
            Result<Box> Elst = ExactlyOne(*Children, Fcc("elst"), "edts");
            if (!Elst) {
                return std::unexpected(Elst.error());
            }
            const std::uint8_t Version = Elst->BodySize() > 0 ? Buffer[Elst->Body] : 0;
            Result<std::uint32_t> Count = TableCount(Buffer, *Elst, 4, Version == 1 ? 20 : 12);
            if (!Count) {
                return std::unexpected(Count.error());
            }
            if (*Count > Mp4Limits::MaxEditListEntries) {
                return Reject("edit list too long");
            }
            return {};
        }

        /** mdia: mdhd, hdlr (must be 'soun'), minf. */
        Result<void> MdiaBox(const Box& MdiaB) {
            Result<std::vector<Box>> Children = Walker.Children(MdiaB, 3);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("mdhd"), Fcc("hdlr"), Fcc("minf"), Fcc("udta"), Fcc("free"), Fcc("skip")}, "mdia"); !R) {
                return R;
            }
            Hide(*Children, {Fcc("udta")});
            Result<Box> Hdlr = ExactlyOne(*Children, Fcc("hdlr"), "mdia");
            if (!Hdlr) {
                return std::unexpected(Hdlr.error());
            }
            if (Hdlr->BodySize() < 12 || Be32(&Buffer[Hdlr->Body + 8]) != Fcc("soun")) {
                return Reject("the track is not an audio track");
            }
            Result<Box> Mdhd = ExactlyOne(*Children, Fcc("mdhd"), "mdia");
            if (!Mdhd) {
                return std::unexpected(Mdhd.error());
            }
            const std::uint8_t Version = Mdhd->BodySize() > 0 ? Buffer[Mdhd->Body] : 0;
            if (Mdhd->BodySize() < (Version == 1 ? 32u : 20u)) {
                return Reject("truncated mdhd");
            }
            Info.Track.Timescale = Be32(&Buffer[Mdhd->Body + (Version == 1 ? 20 : 12)]);
            if (Info.Track.Timescale == 0 || Info.Track.Timescale > 1'000'000) {
                return Reject(std::format("media timescale {}", Info.Track.Timescale));
            }
            Result<Box> Minf = ExactlyOne(*Children, Fcc("minf"), "mdia");
            if (!Minf) {
                return std::unexpected(Minf.error());
            }
            Result<std::vector<Box>> MinfChildren = Walker.Children(*Minf, 4);
            if (!MinfChildren) {
                return std::unexpected(MinfChildren.error());
            }
            // A sound media header only: vmhd/nmhd/hmhd belong to other track kinds.
            if (Result<void> R = OnlyAllowed(*MinfChildren, {Fcc("smhd"), Fcc("dinf"), Fcc("stbl"), Fcc("free"), Fcc("skip")}, "minf"); !R) {
                return R;
            }
            if (CountOf(*MinfChildren, Fcc("smhd")) > 1 || CountOf(*MinfChildren, Fcc("dinf")) > 1) {
                return Reject("duplicate media header boxes");
            }
            Result<Box> Stbl = ExactlyOne(*MinfChildren, Fcc("stbl"), "minf");
            if (!Stbl) {
                return std::unexpected(Stbl.error());
            }
            return StblBox(*Stbl);
        }

        /** stbl: one sample description and sample tables that fit their boxes. */
        Result<void> StblBox(const Box& StblB) {
            Result<std::vector<Box>> Children = Walker.Children(StblB, 5);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("stsd"), Fcc("stts"), Fcc("stsc"), Fcc("stsz"), Fcc("stco"), Fcc("co64"), Fcc("ctts"),
                                                         Fcc("stss"), Fcc("sgpd"), Fcc("sbgp"), Fcc("sdtp"), Fcc("free"), Fcc("skip")},
                                             "stbl");
                !R) {
                return R;
            }
            for (const std::uint32_t Type : {Fcc("stts"), Fcc("stsc"), Fcc("stsz"), Fcc("ctts"), Fcc("stss"), Fcc("sgpd"), Fcc("sbgp"), Fcc("sdtp")}) {
                if (CountOf(*Children, Type) > 1) {
                    return Reject(std::format("duplicate '{}'", FccText(Type)));
                }
            }
            if (CountOf(*Children, Fcc("stco")) + CountOf(*Children, Fcc("co64")) != 1) {
                return Reject("stbl needs exactly one chunk offset table");
            }
            for (const Box& Child : *Children) {
                Result<void> R = TableBox(Child);
                if (!R) {
                    return R;
                }
            }
            for (const std::uint32_t Required : {Fcc("stsd"), Fcc("stts"), Fcc("stsc"), Fcc("stsz")}) {
                if (CountOf(*Children, Required) != 1) {
                    return Reject(std::format("stbl needs exactly one '{}'", FccText(Required)));
                }
            }
            return {};
        }

        /** One stbl child. */
        Result<void> TableBox(const Box& Table) {
            switch (Table.Type) {
                case Fcc("stsd"): return StsdBox(Table);
                case Fcc("stts"): {
                    Result<std::uint32_t> Count = TableCount(Buffer, Table, 4, 8);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        StsTotal += Be32(&Buffer[Table.Body + 8 + Index * 8ull]);
                    }
                    return {};
                }
                case Fcc("stsc"): {
                    Result<std::uint32_t> Count = TableCount(Buffer, Table, 4, 12);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    std::uint32_t Previous = 0;
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        const std::uint8_t* Entry = &Buffer[Table.Body + 8 + Index * 12ull];
                        const std::uint32_t FirstChunk = Be32(Entry);
                        const std::uint32_t PerChunk = Be32(Entry + 4);
                        const std::uint32_t Description = Be32(Entry + 8);
                        if ((Index == 0 && FirstChunk != 1) || FirstChunk <= Previous || PerChunk == 0 || Description != 1) {
                            return Reject("inconsistent stsc");
                        }
                        Previous = FirstChunk;
                        Info.SampleToChunk.emplace_back(FirstChunk, PerChunk);
                    }
                    return {};
                }
                case Fcc("stsz"): {
                    if (Table.BodySize() < 12) {
                        return Reject("truncated stsz");
                    }
                    Info.FixedSampleSize = Be32(&Buffer[Table.Body + 4]);
                    if (Info.FixedSampleSize > Mp4Limits::MaxSampleBytes) {
                        return Reject("sample larger than any AAC frame");
                    }
                    Result<std::uint32_t> Count = TableCount(Buffer, Table, 8, Info.FixedSampleSize == 0 ? 4 : 0);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    Info.SampleCount = *Count;
                    if (Info.FixedSampleSize == 0) {
                        Info.SampleSizes.reserve(*Count);
                        for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                            const std::uint32_t Size = Be32(&Buffer[Table.Body + 12 + Index * 4ull]);
                            if (Size > Mp4Limits::MaxSampleBytes) {
                                return Reject("sample larger than any AAC frame");
                            }
                            Info.SampleSizes.push_back(Size);
                        }
                    }
                    return {};
                }
                case Fcc("stco"):
                case Fcc("co64"): {
                    const bool bWide = Table.Type == Fcc("co64");
                    Result<std::uint32_t> Count = TableCount(Buffer, Table, 4, bWide ? 8 : 4);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    Info.ChunkOffsets.reserve(*Count);
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        const std::uint8_t* Entry = &Buffer[Table.Body + 8 + Index * (bWide ? 8ull : 4ull)];
                        const std::uint64_t Offset = bWide ? Be64(Entry) : Be32(Entry);
                        if (Offset >= FileSize) {
                            return Reject("chunk offset past the end of the file");
                        }
                        Info.ChunkOffsets.push_back(Offset);
                    }
                    return {};
                }
                case Fcc("ctts"):
                case Fcc("stss"): {
                    Result<std::uint32_t> Count = TableCount(Buffer, Table, 4, Table.Type == Fcc("ctts") ? 8 : 4);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    return {};
                }
                case Fcc("sgpd"):
                case Fcc("sbgp"):
                case Fcc("sdtp"):
                case Fcc("free"):
                case Fcc("skip"): return {}; // bounded by their box; nothing we rely on
            }
            return Reject(std::format("unexpected '{}' box in 'stbl'", FccText(Table.Type)));
        }

        /** stsd: exactly one `mp4a` entry. */
        Result<void> StsdBox(const Box& Stsd) {
            if (Stsd.BodySize() < 8) {
                return Reject("truncated stsd");
            }
            if (Be32(&Buffer[Stsd.Body + 4]) != 1) {
                return Reject("stsd must hold exactly one sample entry");
            }
            Result<std::vector<Box>> Entries = Walker.Children(Stsd.Body + 8, Stsd.End, 6);
            if (!Entries) {
                return std::unexpected(Entries.error());
            }
            if (Entries->size() != 1) {
                return Reject("stsd entry count does not match its boxes");
            }
            const Box& Entry = Entries->front();
            if (Entry.Type != Fcc("mp4a")) {
                return Reject(std::format("codec '{}' is not AAC", FccText(Entry.Type)));
            }
            // SampleEntry: reserved 6, data_reference_index 2; AudioSampleEntry v0: version 2,
            // revision 2, vendor 4, channelcount 2, samplesize 2, pre_defined 2, reserved 2, samplerate 4.
            if (Entry.BodySize() < 28) {
                return Reject("truncated mp4a");
            }
            if (Be16(&Buffer[Entry.Body + 8]) != 0) {
                return Reject("QuickTime sound description versions are not accepted");
            }
            const std::uint16_t Channels = Be16(&Buffer[Entry.Body + 16]);
            if (Channels < 1 || Channels > 2) {
                return Reject(std::format("{} channels (1 or 2 accepted)", Channels));
            }
            Result<std::vector<Box>> Children = Walker.Children(Entry.Body + 28, Entry.End, 7);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("esds"), Fcc("btrt")}, "mp4a"); !R) {
                return R;
            }
            if (CountOf(*Children, Fcc("btrt")) > 1) {
                return Reject("duplicate btrt");
            }
            Result<Box> Esds = ExactlyOne(*Children, Fcc("esds"), "mp4a");
            if (!Esds) {
                return std::unexpected(Esds.error());
            }
            return EsdsBox(*Esds);
        }

        /** esds: ES_Descriptor → DecoderConfigDescriptor (OTI 0x40, audio) → AudioSpecificConfig. */
        Result<void> EsdsBox(const Box& Esds) {
            if (Esds.BodySize() < 4 || Buffer[Esds.Body] != 0) {
                return Reject("esds version");
            }
            Result<std::pair<std::size_t, std::size_t>> Es = ReadDescriptor(Buffer, Esds.Body + 4, Esds.End, 0x03);
            if (!Es) {
                return std::unexpected(Es.error());
            }
            std::size_t At = Es->first;
            if (Es->second - At < 3) {
                return Reject("esds: truncated ES_Descriptor");
            }
            const std::uint8_t Flags = Buffer[At + 2];
            At += 3;
            if (Flags & 0x80u) { // streamDependenceFlag: dependsOn_ES_ID
                At += 2;
            }
            if (Flags & 0x40u) { // URL_Flag: an external stream; never in a self-contained file
                return Reject("esds: URL streams are not accepted");
            }
            if (Flags & 0x20u) { // OCRstreamFlag
                At += 2;
            }
            if (At > Es->second) {
                return Reject("esds: truncated ES_Descriptor");
            }
            Result<std::pair<std::size_t, std::size_t>> Dcd = ReadDescriptor(Buffer, At, Es->second, 0x04);
            if (!Dcd) {
                return std::unexpected(Dcd.error());
            }
            if (Dcd->second - Dcd->first < 13) {
                return Reject("esds: truncated DecoderConfigDescriptor");
            }
            const std::uint8_t ObjectType = Buffer[Dcd->first];
            if (ObjectType != 0x40) {
                return Reject(std::format("objectTypeIndication 0x{:02x} is not MPEG-4 audio", ObjectType));
            }
            if ((Buffer[Dcd->first + 1] >> 2) != 0x05) {
                return Reject("esds: stream type is not audio");
            }
            Result<std::pair<std::size_t, std::size_t>> Dsi = ReadDescriptor(Buffer, Dcd->first + 13, Dcd->second, 0x05);
            if (!Dsi) {
                return std::unexpected(Dsi.error());
            }
            return AudioSpecificConfig(Buffer.subspan(Dsi->first, Dsi->second - Dsi->first));
        }

        /** AAC-LC (2), or HE-AAC v1 (5) over an AAC-LC core; mono or stereo. */
        Result<void> AudioSpecificConfig(const Bytes Config) {
            BitReader Reader(Config);
            const std::optional<std::uint32_t> ObjectType = Reader.Read(5);
            if (!ObjectType) {
                return Reject("empty AudioSpecificConfig");
            }
            if (*ObjectType != 2 && *ObjectType != 5) {
                return Reject(std::format("audioObjectType {} (AAC-LC or HE-AAC v1 accepted)", *ObjectType));
            }
            Result<std::uint32_t> Rate = ReadSampleRate(Reader);
            if (!Rate) {
                return std::unexpected(Rate.error());
            }
            const std::optional<std::uint32_t> ChannelConfig = Reader.Read(4);
            if (!ChannelConfig) {
                return Reject("truncated AudioSpecificConfig");
            }
            if (*ChannelConfig < 1 || *ChannelConfig > 2) {
                return Reject(std::format("channel configuration {} (mono or stereo accepted)", *ChannelConfig));
            }
            if (*ObjectType == 5) {
                // Explicit SBR signalling: extension sample rate, then the core object type.
                if (Result<std::uint32_t> Extension = ReadSampleRate(Reader); !Extension) {
                    return std::unexpected(Extension.error());
                }
                const std::optional<std::uint32_t> Core = Reader.Read(5);
                if (!Core || *Core != 2) {
                    return Reject("HE-AAC must sit on an AAC-LC core");
                }
            }
            Info.Track.AudioObjectType = static_cast<std::uint8_t>(*ObjectType);
            Info.Track.SampleRate = *Rate;
            Info.Track.Channels = *ChannelConfig;
            return {};
        }

        /** mvex: one trex naming our track, optional mehd. */
        Result<void> MvexBox(const Box& Mvex) {
            Result<std::vector<Box>> Children = Walker.Children(Mvex, 2);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("trex"), Fcc("mehd")}, "mvex"); !R) {
                return R;
            }
            if (CountOf(*Children, Fcc("mehd")) > 1) {
                return Reject("duplicate mehd");
            }
            Result<Box> Trex = ExactlyOne(*Children, Fcc("trex"), "mvex");
            if (!Trex) {
                return std::unexpected(Trex.error());
            }
            if (Trex->BodySize() < 24) {
                return Reject("truncated trex");
            }
            if (Be32(&Buffer[Trex->Body + 4]) != Info.Track.TrackId || Be32(&Buffer[Trex->Body + 8]) != 1) {
                return Reject("trex does not describe the audio track");
            }
            Info.TrexDefaultSampleSize = Be32(&Buffer[Trex->Body + 16]);
            if (Info.TrexDefaultSampleSize > Mp4Limits::MaxSampleBytes) {
                return Reject("default sample size larger than any AAC frame");
            }
            return {};
        }

        /** Strict child walker over the moov. */
        BoxWalker Walker;
        /** moov bytes. */
        Bytes Buffer;
        /** Absolute offset of the moov. */
        std::uint64_t MoovStart = 0;
        /** File size (for chunk offsets). */
        std::uint64_t FileSize = 0;
        /** Sum of stts sample counts. */
        std::uint64_t StsTotal = 0;
        /** The result being built. */
        MoovInfo Info;
    };

    /** Absolute byte range the samples of one moof occupy. */
    struct DataRange {
        /** First sample byte. */
        std::uint64_t Start = 0;
        /** One past the last sample byte. */
        std::uint64_t End = 0;
    };

    /** Validates one moof (Buffer = the box; MoofStart absolute) and returns where its samples are. */
    Result<DataRange> ValidateMoof(const Bytes Buffer, const std::uint64_t MoofStart, const Mp4AudioTrack& Track, const std::uint32_t TrexDefaultSize) {
        BoxWalker Walker(Buffer);
        Result<std::vector<Box>> Children = Walker.Children(8, Buffer.size(), 1);
        if (!Children) {
            return std::unexpected(Children.error());
        }
        if (Result<void> R = OnlyAllowed(*Children, {Fcc("mfhd"), Fcc("traf")}, "moof"); !R) {
            return std::unexpected(R.error());
        }
        Result<Box> Mfhd = ExactlyOne(*Children, Fcc("mfhd"), "moof");
        if (!Mfhd) {
            return std::unexpected(Mfhd.error());
        }
        if (Mfhd->BodySize() < 8) {
            return Reject("truncated mfhd");
        }
        Result<Box> Traf = ExactlyOne(*Children, Fcc("traf"), "moof");
        if (!Traf) {
            return std::unexpected(Traf.error());
        }
        Result<std::vector<Box>> TrafChildren = Walker.Children(*Traf, 2);
        if (!TrafChildren) {
            return std::unexpected(TrafChildren.error());
        }
        // No senc/saiz/saio (encryption) or PIFF uuid boxes: plain AAC only.
        if (Result<void> R = OnlyAllowed(*TrafChildren, {Fcc("tfhd"), Fcc("tfdt"), Fcc("trun"), Fcc("sbgp"), Fcc("sgpd")}, "traf"); !R) {
            return std::unexpected(R.error());
        }
        if (TrafChildren->empty() || TrafChildren->front().Type != Fcc("tfhd") || CountOf(*TrafChildren, Fcc("tfhd")) != 1) {
            return Reject("traf must start with its one tfhd");
        }
        if (CountOf(*TrafChildren, Fcc("tfdt")) > 1) {
            return Reject("duplicate tfdt");
        }
        const std::size_t Truns = CountOf(*TrafChildren, Fcc("trun"));
        if (Truns < 1 || Truns > static_cast<std::size_t>(Mp4Limits::MaxTrunsPerTraf)) {
            return Reject(std::format("{} trun boxes in a fragment", Truns));
        }

        // tfhd: version/flags, track_ID, then the fields its flags announce, in order.
        const Box& Tfhd = TrafChildren->front();
        if (Tfhd.BodySize() < 8) {
            return Reject("truncated tfhd");
        }
        const std::uint32_t TfhdFlags = Be24(&Buffer[Tfhd.Body + 1]);
        if (Be32(&Buffer[Tfhd.Body + 4]) != Track.TrackId) {
            return Reject("fragment for another track");
        }
        std::size_t Field = Tfhd.Body + 8;
        const std::size_t Needed = 8 + ((TfhdFlags & 0x01u) ? 8u : 0u) + ((TfhdFlags & 0x02u) ? 4u : 0u) + ((TfhdFlags & 0x08u) ? 4u : 0u) +
                                   ((TfhdFlags & 0x10u) ? 4u : 0u) + ((TfhdFlags & 0x20u) ? 4u : 0u);
        if (Tfhd.BodySize() < Needed) {
            return Reject("tfhd shorter than its flags");
        }
        std::uint64_t Base = MoofStart; // default-base-is-moof, and the rule for a lone traf without a base
        if (TfhdFlags & 0x01u) {
            Base = Be64(&Buffer[Field]);
            Field += 8;
        }
        if (TfhdFlags & 0x02u) {
            if (Be32(&Buffer[Field]) != 1) {
                return Reject("fragment names a missing sample description");
            }
            Field += 4;
        }
        if (TfhdFlags & 0x08u) {
            Field += 4;
        }
        std::uint32_t DefaultSize = TrexDefaultSize;
        if (TfhdFlags & 0x10u) {
            DefaultSize = Be32(&Buffer[Field]);
        }
        if (DefaultSize > Mp4Limits::MaxSampleBytes) {
            return Reject("default sample size larger than any AAC frame");
        }

        DataRange Range{~0ull, 0};
        std::uint64_t Next = Base;
        std::uint64_t TotalSamples = 0;
        for (const Box& Trun : *TrafChildren) {
            if (Trun.Type != Fcc("trun")) {
                continue;
            }
            if (Trun.BodySize() < 8) {
                return Reject("truncated trun");
            }
            const std::uint32_t Flags = Be24(&Buffer[Trun.Body + 1]);
            const std::uint32_t Count = Be32(&Buffer[Trun.Body + 4]);
            const std::size_t Fixed = 8 + ((Flags & 0x001u) ? 4u : 0u) + ((Flags & 0x004u) ? 4u : 0u);
            const std::size_t PerSample = ((Flags & 0x100u) ? 4u : 0u) + ((Flags & 0x200u) ? 4u : 0u) + ((Flags & 0x400u) ? 4u : 0u) + ((Flags & 0x800u) ? 4u : 0u);
            TotalSamples += Count;
            if (Count > Mp4Limits::MaxTableEntries || TotalSamples > Mp4Limits::MaxTableEntries) {
                return Reject("too many samples in a fragment");
            }
            if (Trun.BodySize() < Fixed || static_cast<std::uint64_t>(Count) * PerSample > Trun.BodySize() - Fixed) {
                return Reject(std::format("trun sample count {} is larger than the box", Count));
            }
            if (!(Flags & 0x200u) && DefaultSize == 0 && Count > 0) {
                return Reject("trun samples have no size");
            }
            std::uint64_t Start = Next;
            if (Flags & 0x001u) {
                const auto DataOffset = static_cast<std::int32_t>(Be32(&Buffer[Trun.Body + 8]));
                if (DataOffset < 0 && static_cast<std::uint64_t>(-static_cast<std::int64_t>(DataOffset)) > Base) {
                    return Reject("trun data offset before the file start");
                }
                Start = Base + static_cast<std::uint64_t>(static_cast<std::int64_t>(DataOffset));
            }
            std::uint64_t RunBytes = 0;
            const std::size_t SizeAt = ((Flags & 0x100u) ? 4u : 0u);
            for (std::uint32_t Index = 0; Index < Count; ++Index) {
                std::uint32_t Size = DefaultSize;
                if (Flags & 0x200u) {
                    Size = Be32(&Buffer[Trun.Body + Fixed + Index * PerSample + SizeAt]);
                }
                if (Size > Mp4Limits::MaxSampleBytes) {
                    return Reject("sample larger than any AAC frame");
                }
                RunBytes += Size;
            }
            if (Count > 0) {
                Range.Start = std::min(Range.Start, Start);
                Range.End = std::max(Range.End, Start + RunBytes);
            }
            Next = Start + RunBytes;
        }
        if (TotalSamples == 0) {
            return Reject("fragment without samples");
        }
        return Range;
    }

    /** Boxes that may sit between fragments and that nothing (not even Media Foundation) needs. */
    bool IsSkippableBetweenFragments(const std::uint32_t Type) {
        return Type == Fcc("free") || Type == Fcc("skip") || Type == Fcc("styp") || Type == Fcc("emsg") || Type == Fcc("prft");
    }

    /** Top-level box types the gate understands (everything else is refused; `mfra` included, nothing needs it). */
    bool IsKnownTopLevel(const std::uint32_t Type) {
        for (const std::uint32_t Known : {Fcc("ftyp"), Fcc("moov"), Fcc("sidx"), Fcc("moof"), Fcc("mdat"), Fcc("meta"), Fcc("uuid"), Fcc("free"), Fcc("skip"), Fcc("wide")}) {
            if (Type == Known) {
                return true;
            }
        }
        return false;
    }

    /** One moof + mdat pair, or one skippable box, starting at Pos; returns the next offset. */
    Result<std::uint64_t> ValidateFragmentUnit(IByteSource& Source, const std::uint64_t Pos, const std::uint64_t Limit, const MoovInfo& Moov,
                                               bool& bSawMoof) {
        Result<TopBox> Top = ReadTopBox(Source, Pos, Limit);
        if (!Top) {
            return std::unexpected(Top.error());
        }
        if (IsSkippableBetweenFragments(Top->Type)) {
            if (Top->Type == Fcc("styp") && Top->End - Top->Start > Mp4Limits::MaxTypeBoxBytes) {
                return Reject("styp too large");
            }
            return Top->End;
        }
        if (Top->Type != Fcc("moof")) {
            return Reject(std::format("unexpected '{}' box between fragments", FccText(Top->Type)));
        }
        if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxMoofBytes) {
            return Reject("moof too large");
        }
        Result<std::vector<std::uint8_t>> Moof = ReadWhole(Source, *Top);
        if (!Moof) {
            return std::unexpected(Moof.error());
        }
        Result<DataRange> Range = ValidateMoof(*Moof, Top->Start, Moov.Track, Moov.TrexDefaultSampleSize);
        if (!Range) {
            return std::unexpected(Range.error());
        }
        Result<TopBox> Mdat = ReadTopBox(Source, Top->End, Limit);
        if (!Mdat) {
            return std::unexpected(Mdat.error());
        }
        if (Mdat->Type != Fcc("mdat")) {
            return Reject("moof not followed by its mdat");
        }
        if (Range->Start < Mdat->Body || Range->End > Mdat->End) {
            return Reject("fragment samples lie outside their mdat");
        }
        bSawMoof = true;
        return Mdat->End;
    }

    /** Every chunk of a non-fragmented file lies inside an mdat, and the tables account for every sample. */
    Result<void> ValidateChunks(const MoovInfo& Moov, const std::vector<std::pair<std::uint64_t, std::uint64_t>>& Mdats) {
        if (Moov.SampleToChunk.empty() || Moov.ChunkOffsets.empty()) {
            return Reject("sample tables without chunks");
        }
        std::uint64_t Sample = 0;
        std::size_t Run = 0;
        for (std::size_t Chunk = 0; Chunk < Moov.ChunkOffsets.size(); ++Chunk) {
            while (Run + 1 < Moov.SampleToChunk.size() && Moov.SampleToChunk[Run + 1].first <= Chunk + 1) {
                ++Run;
            }
            const std::uint32_t PerChunk = Moov.SampleToChunk[Run].second;
            if (Sample + PerChunk > Moov.SampleCount) {
                return Reject("stsc maps more samples than stsz holds");
            }
            std::uint64_t ChunkBytes = 0;
            for (std::uint32_t Index = 0; Index < PerChunk; ++Index) {
                ChunkBytes += Moov.FixedSampleSize != 0 ? Moov.FixedSampleSize : Moov.SampleSizes[static_cast<std::size_t>(Sample + Index)];
            }
            Sample += PerChunk;
            const std::uint64_t Start = Moov.ChunkOffsets[Chunk];
            const bool bInside = std::any_of(Mdats.begin(), Mdats.end(), [&](const auto& M) { return Start >= M.first && Start + ChunkBytes <= M.second; });
            if (!bInside) {
                return Reject("chunk lies outside every mdat");
            }
        }
        if (Sample != Moov.SampleCount) {
            return Reject("stsc maps fewer samples than stsz holds");
        }
        return {};
    }
} // namespace

/** Keeps what Open() learned about the moov for the lazy fragment checks. */
struct Mp4ValidatingSource::State {
    /** The moov facts the fragment checks need. */
    MoovInfo Moov;
};

Mp4ValidatingSource::Mp4ValidatingSource(std::shared_ptr<IByteSource> InInner, const std::uint64_t InFileSize)
    : Inner(std::move(InInner)), FileSize(InFileSize), Facts(std::make_unique<State>()) {}

Mp4ValidatingSource::~Mp4ValidatingSource() = default;

Result<std::shared_ptr<Mp4ValidatingSource>> Mp4ValidatingSource::Open(std::shared_ptr<IByteSource> Inner) {
    if (!Inner) {
        return MakeError(ErrorCode::InvalidArgument, "no byte source");
    }
    const std::optional<std::uint64_t> Size = Inner->Size();
    if (!Size || *Size < 16) {
        return Reject("stream size unknown or too small");
    }
    std::shared_ptr<Mp4ValidatingSource> Gate(new Mp4ValidatingSource(Inner, *Size));
    IByteSource& Source = *Inner;
    const std::uint64_t FileSize = *Size;

    std::optional<MoovInfo> Moov;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> Mdats; // body ranges, non-fragmented files
    std::optional<std::uint64_t> CoverageStart;
    bool bSawFtyp = false;
    std::uint64_t Pos = 0;
    while (Pos < FileSize) {
        if (CoverageStart && Pos == *CoverageStart) {
            break; // the sidx-indexed fragments are validated when first read
        }
        if (++Gate->TopLevelBoxes > Mp4Limits::MaxTopLevelBoxes) {
            return Reject("too many top-level boxes");
        }
        Result<TopBox> Top = ReadTopBox(Source, Pos, CoverageStart ? *CoverageStart : FileSize);
        if (!Top) {
            return std::unexpected(Top.error());
        }
        if (!bSawFtyp && Top->Type != Fcc("ftyp")) {
            return Reject("the file does not start with ftyp");
        }
        if (!IsKnownTopLevel(Top->Type)) {
            return Reject(std::format("unexpected top-level '{}' box", FccText(Top->Type)));
        }
        switch (Top->Type) {
            case Fcc("ftyp"):
                if (bSawFtyp || Top->End - Top->Start > Mp4Limits::MaxTypeBoxBytes) {
                    return Reject("bad ftyp");
                }
                bSawFtyp = true;
                break;
            case Fcc("moov"): {
                if (Moov) {
                    return Reject("two moov boxes");
                }
                if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxMoovBytes) {
                    return Reject("moov too large");
                }
                Result<std::vector<std::uint8_t>> Buffer = ReadWhole(Source, *Top);
                if (!Buffer) {
                    return std::unexpected(Buffer.error());
                }
                Result<MoovInfo> Info = MoovValidator(*Buffer, Top->Start, FileSize).Run();
                if (!Info) {
                    return std::unexpected(Info.error());
                }
                Moov = std::move(*Info);
                break;
            }
            case Fcc("sidx"): {
                if (!Moov || !Moov->Track.bFragmented || CoverageStart) {
                    return Reject("sidx out of place");
                }
                if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxSidxBytes) {
                    return Reject("sidx too large");
                }
                Result<std::vector<std::uint8_t>> Buffer = ReadWhole(Source, *Top);
                if (!Buffer) {
                    return std::unexpected(Buffer.error());
                }
                const std::vector<std::uint8_t>& B = *Buffer;
                const std::size_t Body = 8;
                if (B.size() < Body + 4) {
                    return Reject("truncated sidx");
                }
                const std::uint8_t Version = B[Body];
                const std::size_t Fixed = 4 + 4 + 4 + (Version == 0 ? 8u : 16u) + 4; // vf, reference_ID, timescale, times, reserved + count
                if (B.size() < Body + Fixed) {
                    return Reject("truncated sidx");
                }
                // reference_ID is not checked: it only names the stream, and a writer that numbers
                // it differently would otherwise lose native playback for nothing.
                if (Be32(&B[Body + 8]) == 0) {
                    return Reject("sidx timescale 0");
                }
                const std::uint64_t FirstOffset = Version == 0 ? Be32(&B[Body + 16]) : Be64(&B[Body + 20]);
                const std::uint16_t Count = Be16(&B[Body + Fixed - 2]);
                if (Count == 0 || static_cast<std::size_t>(Count) * 12 > B.size() - Body - Fixed) {
                    return Reject("sidx reference count does not fit the box");
                }
                if (FirstOffset > FileSize - Top->End) {
                    return Reject("sidx points past the end of the file");
                }
                std::uint64_t At = Top->End + FirstOffset;
                CoverageStart = At;
                for (std::uint16_t Index = 0; Index < Count; ++Index) {
                    const std::uint32_t Word = Be32(&B[Body + Fixed + Index * 12ull]);
                    if (Word & 0x8000'0000u) {
                        return Reject("hierarchical sidx is not accepted");
                    }
                    const std::uint32_t Referenced = Word & 0x7FFF'FFFFu;
                    if (Referenced < 16 || Referenced > FileSize - At) {
                        return Reject("sidx segment runs past the end of the file");
                    }
                    Gate->Segments.push_back(Segment{At, At + Referenced, false});
                    At += Referenced;
                }
                Gate->CoverageEnd = At;
                break;
            }
            case Fcc("moof"): {
                if (!Moov || !Moov->Track.bFragmented) {
                    return Reject("moof without a fragmented moov");
                }
                bool bSawMoof = false;
                Result<std::uint64_t> NextPos = ValidateFragmentUnit(Source, Pos, CoverageStart ? *CoverageStart : FileSize, *Moov, bSawMoof);
                if (!NextPos) {
                    return std::unexpected(NextPos.error());
                }
                Pos = *NextPos;
                continue;
            }
            case Fcc("mdat"):
                if (Moov && Moov->Track.bFragmented) {
                    return Reject("mdat without a moof");
                }
                Mdats.emplace_back(Top->Body, Top->End);
                break;
            case Fcc("meta"):
            case Fcc("uuid"):
                Gate->HiddenTypeOffsets.push_back(Top->Start + 4);
                break;
            case Fcc("free"):
            case Fcc("skip"):
            case Fcc("wide"):
                break;
        }
        Pos = Top->End;
    }
    if (!Moov) {
        return Reject("no moov box");
    }
    if (!Moov->Track.bFragmented) {
        if (Mdats.empty()) {
            return Reject("no mdat box");
        }
        if (Result<void> Chunks = ValidateChunks(*Moov, Mdats); !Chunks) {
            return std::unexpected(Chunks.error());
        }
    }
    Gate->HiddenTypeOffsets.insert(Gate->HiddenTypeOffsets.end(), Moov->HiddenTypeOffsets.begin(), Moov->HiddenTypeOffsets.end());
    Gate->Track = Moov->Track;
    Gate->Track.bIndexed = CoverageStart.has_value();
    if (CoverageStart) {
        Gate->EagerEnd = *CoverageStart;
        Gate->TailPos = Gate->CoverageEnd;
    } else {
        Gate->EagerEnd = FileSize;
        Gate->CoverageEnd = FileSize;
        Gate->TailPos = FileSize;
    }
    Gate->Facts->Moov = std::move(*Moov);
    return Gate;
}

Result<void> Mp4ValidatingSource::ValidateFragmentRun(const std::uint64_t Start, const std::uint64_t End) {
    bool bSawMoof = false;
    std::uint64_t Pos = Start;
    while (Pos < End) {
        if (++TopLevelBoxes > Mp4Limits::MaxTopLevelBoxes) {
            return Reject("too many top-level boxes");
        }
        Result<std::uint64_t> NextPos = ValidateFragmentUnit(*Inner, Pos, End, Facts->Moov, bSawMoof);
        if (!NextPos) {
            return std::unexpected(NextPos.error());
        }
        Pos = *NextPos;
    }
    if (!bSawMoof) {
        return Reject("sidx segment without a fragment");
    }
    return {};
}

Result<void> Mp4ValidatingSource::EnsureValidated(const std::uint64_t Offset, const std::uint64_t End) {
    std::uint64_t Pos = std::max(Offset, EagerEnd);
    while (Pos < End) {
        if (Pos < CoverageEnd) {
            // The segment containing Pos (segments are contiguous from EagerEnd).
            auto It = std::upper_bound(Segments.begin(), Segments.end(), Pos, [](const std::uint64_t Value, const Segment& S) { return Value < S.Start; });
            Segment& Current = *std::prev(It);
            if (!Current.bValidated) {
                if (Result<void> Run = ValidateFragmentRun(Current.Start, Current.End); !Run) {
                    return Run;
                }
                Current.bValidated = true;
            }
            Pos = Current.End;
            continue;
        }
        // Tail after the indexed segments: walk it in order up to Pos.
        while (TailPos <= Pos && TailPos < FileSize) {
            if (++TopLevelBoxes > Mp4Limits::MaxTopLevelBoxes) {
                return Reject("too many top-level boxes");
            }
            bool bSawMoof = false;
            Result<std::uint64_t> NextPos = ValidateFragmentUnit(*Inner, TailPos, FileSize, Facts->Moov, bSawMoof);
            if (!NextPos) {
                return std::unexpected(NextPos.error());
            }
            TailPos = *NextPos;
        }
        Pos = TailPos;
    }
    return {};
}

Result<std::size_t> Mp4ValidatingSource::ReadAt(const std::uint64_t Offset, const std::span<std::byte> Out) {
    std::scoped_lock Lock(Mutex);
    if (bFailed) {
        return MakeError(ErrorCode::DecodeError, "MP4 rejected earlier in this stream");
    }
    if (Offset < FileSize && !Out.empty()) {
        const std::uint64_t End = Offset + std::min<std::uint64_t>(Out.size(), FileSize - Offset);
        if (Result<void> Checked = EnsureValidated(Offset, End); !Checked) {
            bFailed = true;
            return std::unexpected(Checked.error());
        }
    }
    return Inner->ReadAt(Offset, Out);
}

} // namespace unsignedhx
