#include "engine/Public/Audio/Mp4SampleReader.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "engine/Public/Audio/Mp4Validator.h"

// Our own MP4 sample reader (ADR-0256). Every number in the file is hostile until checked:
// sizes against the parent box and the file, counts against Mp4Limits / Mp4ReaderLimits and the
// bytes that hold them, times against MaxMediaTime. The box tree is walked level by level with
// the nesting written out in code (moov/trak/mdia/minf/stbl/stsd/mp4a/esds), never by recursing
// into whatever the file contains.

namespace unsignedhx {

namespace {
    /** Read-only view of one header box held in memory (moov, moof, sidx). */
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

    /** A four-character code made printable for messages (hostile bytes become '?'). */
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

    /** The one failure kind: the player already treats DecodeError as "skip this track". */
    std::unexpected<Error> Bad(const std::string_view Rule) { return MakeError(ErrorCode::DecodeError, std::format("MP4 reader: {}", Rule)); }

    /**
     * Value converted from one timescale to another, or nullopt if the result passes
     * MaxMediaTime. Split into quotient and remainder so no intermediate product overflows:
     * the remainder is below From (≤ 2^32) and To ≤ 2^32.
     */
    std::optional<std::uint64_t> ScaleTime(const std::uint64_t Value, const std::uint32_t From, const std::uint32_t To) {
        if (From == 0) {
            return std::nullopt;
        }
        if (From == To) {
            return Value <= Mp4ReaderLimits::MaxMediaTime ? std::optional<std::uint64_t>(Value) : std::nullopt;
        }
        const std::uint64_t Quotient = Value / From;
        const std::uint64_t Remainder = Value % From;
        if (To != 0 && Quotient > Mp4ReaderLimits::MaxMediaTime / To) {
            return std::nullopt;
        }
        const std::uint64_t Out = Quotient * To + Remainder * To / From;
        return Out <= Mp4ReaderLimits::MaxMediaTime ? std::optional<std::uint64_t>(Out) : std::nullopt;
    }

    /** One box inside a header buffer; offsets relative to the buffer. */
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

    /**
     * Child walker over a header box held in memory: children must tile the parent exactly, use
     * 32-bit sizes, and stay within the depth and box budget.
     */
    class Walker {
    public:
        /** @param InBuffer The header box's bytes. */
        explicit Walker(const Bytes InBuffer) : Buffer(InBuffer) {}

        /** Children of [Begin, End) at Depth. */
        Result<std::vector<Box>> Children(std::size_t Begin, const std::size_t End, const int Depth) {
            if (Depth > Mp4Limits::MaxDepth) {
                return Bad("boxes nested too deep");
            }
            if (Begin > End || End > Buffer.size()) {
                return Bad("box range outside its parent");
            }
            std::vector<Box> Out;
            while (Begin < End) {
                if (End - Begin < 8) {
                    return Bad("truncated box header");
                }
                const std::uint32_t Size = Be32(&Buffer[Begin]);
                const std::uint32_t Type = Be32(&Buffer[Begin + 4]);
                if (Size < 8 || Size > End - Begin) {
                    return Bad(std::format("'{}' box size {} does not fit its parent", FccText(Type), Size));
                }
                if (++Count > Mp4Limits::MaxBoxesPerHeader) {
                    return Bad("too many boxes");
                }
                Box Child{Type, Begin, Begin + 8, Begin + Size};
                if (Type == Fcc("uuid")) {
                    if (Size < 24) {
                        return Bad("truncated uuid box");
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

    private:
        /** The bytes. */
        Bytes Buffer;
        /** Boxes seen so far (capped). */
        int Count = 0;
    };

    /** Number of children of one type. */
    std::size_t CountOf(const std::vector<Box>& Children, const std::uint32_t Type) {
        return static_cast<std::size_t>(std::count_if(Children.begin(), Children.end(), [&](const Box& B) { return B.Type == Type; }));
    }

    /** The single child of a type; an error for none or several. */
    Result<Box> ExactlyOne(const std::vector<Box>& Children, const std::uint32_t Type, const std::string_view Parent) {
        if (CountOf(Children, Type) != 1) {
            return Bad(std::format("'{}' needs exactly one '{}'", Parent, FccText(Type)));
        }
        return *std::find_if(Children.begin(), Children.end(), [&](const Box& B) { return B.Type == Type; });
    }

    /** At most one child of a type. */
    Result<std::optional<Box>> AtMostOne(const std::vector<Box>& Children, const std::uint32_t Type, const std::string_view Parent) {
        const std::size_t Count = CountOf(Children, Type);
        if (Count > 1) {
            return Bad(std::format("'{}' has {} '{}' boxes", Parent, Count, FccText(Type)));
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
                return Bad(std::format("unexpected '{}' box in '{}'", FccText(Child.Type), Parent));
            }
        }
        return {};
    }

    /** A FullBox table: entry_count after Prefix bytes, fixed-size entries that must fit the box. */
    Result<std::uint32_t> TableCount(const Bytes Buffer, const Box& Table, const std::size_t Prefix, const std::size_t EntryBytes) {
        if (Table.BodySize() < Prefix + 4) {
            return Bad(std::format("truncated '{}'", FccText(Table.Type)));
        }
        const std::uint32_t Count = Be32(&Buffer[Table.Body + Prefix]);
        if (Count > Mp4Limits::MaxTableEntries) {
            return Bad(std::format("'{}' has {} entries", FccText(Table.Type), Count));
        }
        if (static_cast<std::uint64_t>(Count) * EntryBytes > Table.BodySize() - Prefix - 4) {
            return Bad(std::format("'{}' entry count {} is larger than the box", FccText(Table.Type), Count));
        }
        return Count;
    }

    /** Reads exactly Out.size() bytes at Offset (sources may return short reads). */
    Result<void> ReadExact(IByteSource& Source, const std::uint64_t Offset, const std::span<std::uint8_t> Out) {
        std::size_t Done = 0;
        while (Done < Out.size()) {
            Result<std::size_t> Got = Source.ReadAt(Offset + Done, std::as_writable_bytes(Out.subspan(Done)));
            if (!Got) {
                return std::unexpected(Got.error());
            }
            if (*Got == 0 || *Got > Out.size() - Done) {
                return Bad("file shorter than its boxes say");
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
     * Reads the header of the top-level box at At, which must end by Limit. A 64-bit size is only
     * accepted for `mdat` and padding (nothing else can legitimately pass 4 GB); size 0 ("to the
     * end of the file") is refused.
     */
    Result<TopBox> ReadTopBox(IByteSource& Source, const std::uint64_t At, const std::uint64_t Limit) {
        if (At > Limit || Limit - At < 8) {
            return Bad("trailing bytes too short for a box header");
        }
        // 8 bytes first: the next 8 are payload unless the size is 64-bit, and a walk over the
        // fragments (a seek) must not touch payload bytes.
        std::array<std::uint8_t, 16> Head{};
        if (Result<void> Read = ReadExact(Source, At, std::span(Head.data(), 8)); !Read) {
            return std::unexpected(Read.error());
        }
        TopBox Out{Be32(Head.data() + 4), At, At + 8, 0};
        std::uint64_t Size = Be32(Head.data());
        if (Size == 0) {
            return Bad("box size 0 (to end of file) is not accepted");
        }
        if (Size == 1) {
            if (Limit - At < 16) {
                return Bad("truncated 64-bit box size");
            }
            if (Out.Type != Fcc("mdat") && Out.Type != Fcc("free") && Out.Type != Fcc("skip")) {
                return Bad(std::format("64-bit size on a '{}' box", FccText(Out.Type)));
            }
            if (Result<void> Read = ReadExact(Source, At + 8, std::span(Head.data() + 8, 8)); !Read) {
                return std::unexpected(Read.error());
            }
            Size = Be64(Head.data() + 8);
            Out.Body = At + 16;
        }
        if (Size < Out.Body - At) {
            return Bad("box smaller than its own header");
        }
        if (Size > Limit - At) {
            return Bad(std::format("'{}' box runs past its parent", FccText(Out.Type)));
        }
        Out.End = At + Size;
        return Out;
    }

    /** Reads a whole top-level box into memory (the caller capped its size). */
    Result<std::vector<std::uint8_t>> ReadWhole(IByteSource& Source, const TopBox& Top) {
        std::vector<std::uint8_t> Buffer(static_cast<std::size_t>(Top.End - Top.Start));
        if (Result<void> Read = ReadExact(Source, Top.Start, Buffer); !Read) {
            return std::unexpected(Read.error());
        }
        return Buffer;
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

    /** A sampling frequency (index or explicit 24-bit value), range-checked. */
    Result<std::uint32_t> ReadSampleRate(BitReader& Reader) {
        const std::optional<std::uint32_t> Index = Reader.Read(4);
        if (!Index) {
            return Bad("truncated AudioSpecificConfig");
        }
        std::uint32_t Rate = 0;
        if (*Index == 15) {
            const std::optional<std::uint32_t> Explicit = Reader.Read(24);
            if (!Explicit) {
                return Bad("truncated AudioSpecificConfig");
            }
            Rate = *Explicit;
        } else if (*Index < SampleRates.size()) {
            Rate = SampleRates[*Index];
        } else {
            return Bad(std::format("reserved sampling frequency index {}", *Index));
        }
        if (Rate < Mp4Limits::MinSampleRate || Rate > Mp4Limits::MaxSampleRate) {
            return Bad(std::format("sample rate {} Hz out of range", Rate));
        }
        return Rate;
    }

    /** An MPEG-4 descriptor header (tag + expandable size, at most 4 bytes); its payload range. */
    Result<std::pair<std::size_t, std::size_t>> ReadDescriptor(const Bytes Buffer, std::size_t At, const std::size_t End, const std::uint8_t Tag) {
        if (At >= End || Buffer[At] != Tag) {
            return Bad(std::format("esds: expected descriptor tag 0x{:02x}", Tag));
        }
        ++At;
        std::size_t Size = 0;
        for (int Index = 0;; ++Index) {
            if (Index == 4 || At >= End) {
                return Bad("esds: bad descriptor size");
            }
            const std::uint8_t Byte = Buffer[At++];
            Size = (Size << 7) | (Byte & 0x7Fu);
            if ((Byte & 0x80u) == 0) {
                break;
            }
        }
        if (Size > End - At) {
            return Bad("esds: descriptor larger than the box");
        }
        return std::make_pair(At, At + Size);
    }

    /** The sample tables of a non-fragmented moov, as found (checked against each other later). */
    struct SampleTables {
        /** stts (sample_count, sample_delta). */
        std::vector<std::pair<std::uint32_t, std::uint32_t>> TimeToSample;
        /** stsc (first_chunk, samples_per_chunk). */
        std::vector<std::pair<std::uint32_t, std::uint32_t>> SampleToChunk;
        /** stsz fixed size (0 = per-sample sizes). */
        std::uint32_t FixedSize = 0;
        /** stsz sample_count. */
        std::uint32_t SampleCount = 0;
        /** stsz per-sample sizes. */
        std::vector<std::uint32_t> Sizes;
        /** stco/co64 chunk offsets. */
        std::vector<std::uint64_t> ChunkOffsets;
    };

    /** What the moov parse produces. */
    struct MoovFacts {
        /** The track (Duration filled in later). */
        Mp4SampleTrack Track;
        /** mvhd timescale (mehd is in it). */
        std::uint32_t MovieTimescale = 0;
        /** mdhd duration (media units; 0 or all-ones = unknown). */
        std::uint64_t MediaDuration = 0;
        /** mehd fragment_duration (movie units; 0 = absent). */
        std::uint64_t FragmentDuration = 0;
        /** trex default_sample_duration. */
        std::uint32_t TrexDuration = 0;
        /** trex default_sample_size. */
        std::uint32_t TrexSize = 0;
        /** First elst entry's media_time (before the timescale is known), if positive. */
        std::uint64_t RawEditMediaTime = 0;
        /** The tables (non-fragmented files). */
        SampleTables Tables;
    };

    /** Parses one moov held in memory (Buffer includes its 8-byte header). */
    class MoovParser {
    public:
        /** @param InBuffer The moov bytes. */
        explicit MoovParser(const Bytes InBuffer) : W(InBuffer), B(InBuffer) {}

        /** Runs the parse. */
        Result<MoovFacts> Run() {
            Result<std::vector<Box>> Children = W.Children(8, B.size(), 1);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("mvhd"), Fcc("trak"), Fcc("mvex"), Fcc("udta"), Fcc("meta"), Fcc("iods"), Fcc("free"), Fcc("skip"), Fcc("uuid")}, "moov");
                !R) {
                return std::unexpected(R.error());
            }
            Result<Box> Mvhd = ExactlyOne(*Children, Fcc("mvhd"), "moov");
            if (!Mvhd) {
                return std::unexpected(Mvhd.error());
            }
            const std::uint8_t MvhdVersion = Mvhd->BodySize() > 0 ? B[Mvhd->Body] : 0;
            if (Mvhd->BodySize() < (MvhdVersion == 1 ? 32u : 20u)) {
                return Bad("truncated mvhd");
            }
            Facts.MovieTimescale = Be32(&B[Mvhd->Body + (MvhdVersion == 1 ? 20 : 12)]);
            if (CountOf(*Children, Fcc("trak")) != 1) {
                return Bad(std::format("{} tracks (exactly one audio track is accepted)", CountOf(*Children, Fcc("trak"))));
            }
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
                Facts.Track.bFragmented = true;
            }
            return std::move(Facts);
        }

    private:
        /** trak: tkhd, optional edts, mdia. */
        Result<void> Trak(const Box& TrakBox) {
            Result<std::vector<Box>> Children = W.Children(TrakBox, 2);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("tkhd"), Fcc("edts"), Fcc("mdia"), Fcc("udta"), Fcc("meta"), Fcc("free"), Fcc("skip")}, "trak"); !R) {
                return R;
            }
            Result<Box> Tkhd = ExactlyOne(*Children, Fcc("tkhd"), "trak");
            if (!Tkhd) {
                return std::unexpected(Tkhd.error());
            }
            const std::uint8_t Version = Tkhd->BodySize() > 0 ? B[Tkhd->Body] : 0;
            if (Tkhd->BodySize() < (Version == 1 ? 24u : 16u)) {
                return Bad("truncated tkhd");
            }
            Facts.Track.TrackId = Be32(&B[Tkhd->Body + (Version == 1 ? 20 : 12)]);
            if (Facts.Track.TrackId == 0) {
                return Bad("track_ID 0");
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

        /** edts: one elst; only its first entry's media_time is used (the priming). */
        Result<void> EdtsBox(const Box& EdtsB) {
            Result<std::vector<Box>> Children = W.Children(EdtsB, 3);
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
            const std::uint8_t Version = Elst->BodySize() > 0 ? B[Elst->Body] : 0;
            const std::size_t EntryBytes = Version == 1 ? 20 : 12;
            Result<std::uint32_t> Count = TableCount(B, *Elst, 4, EntryBytes);
            if (!Count) {
                return std::unexpected(Count.error());
            }
            if (*Count > Mp4Limits::MaxEditListEntries) {
                return Bad("edit list too long");
            }
            if (*Count == 0) {
                return {};
            }
            const std::uint8_t* First = &B[Elst->Body + 8];
            const std::uint64_t MediaTime = Version == 1 ? Be64(First + 8) : Be32(First + 4);
            const bool bEmptyEdit = Version == 1 ? MediaTime == ~0ull : MediaTime == 0xFFFF'FFFFull;
            if (!bEmptyEdit && MediaTime <= Mp4ReaderLimits::MaxMediaTime) {
                Facts.RawEditMediaTime = MediaTime;
            }
            return {};
        }

        /** mdia: mdhd, hdlr 'soun', minf. */
        Result<void> MdiaBox(const Box& MdiaB) {
            Result<std::vector<Box>> Children = W.Children(MdiaB, 3);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("mdhd"), Fcc("hdlr"), Fcc("minf"), Fcc("udta"), Fcc("free"), Fcc("skip")}, "mdia"); !R) {
                return R;
            }
            Result<Box> Hdlr = ExactlyOne(*Children, Fcc("hdlr"), "mdia");
            if (!Hdlr) {
                return std::unexpected(Hdlr.error());
            }
            if (Hdlr->BodySize() < 12 || Be32(&B[Hdlr->Body + 8]) != Fcc("soun")) {
                return Bad("the track is not an audio track");
            }
            Result<Box> Mdhd = ExactlyOne(*Children, Fcc("mdhd"), "mdia");
            if (!Mdhd) {
                return std::unexpected(Mdhd.error());
            }
            const std::uint8_t Version = Mdhd->BodySize() > 0 ? B[Mdhd->Body] : 0;
            if (Mdhd->BodySize() < (Version == 1 ? 32u : 20u)) {
                return Bad("truncated mdhd");
            }
            Facts.Track.Timescale = Be32(&B[Mdhd->Body + (Version == 1 ? 20 : 12)]);
            if (Facts.Track.Timescale == 0 || Facts.Track.Timescale > 1'000'000) {
                return Bad(std::format("media timescale {}", Facts.Track.Timescale));
            }
            const std::uint64_t Duration = Version == 1 ? Be64(&B[Mdhd->Body + 24]) : Be32(&B[Mdhd->Body + 16]);
            const bool bUnknown = Version == 1 ? Duration == ~0ull : Duration == 0xFFFF'FFFFull;
            Facts.MediaDuration = bUnknown || Duration > Mp4ReaderLimits::MaxMediaTime ? 0 : Duration;
            Result<Box> Minf = ExactlyOne(*Children, Fcc("minf"), "mdia");
            if (!Minf) {
                return std::unexpected(Minf.error());
            }
            Result<std::vector<Box>> MinfChildren = W.Children(*Minf, 4);
            if (!MinfChildren) {
                return std::unexpected(MinfChildren.error());
            }
            if (Result<void> R = OnlyAllowed(*MinfChildren, {Fcc("smhd"), Fcc("dinf"), Fcc("stbl"), Fcc("free"), Fcc("skip")}, "minf"); !R) {
                return R;
            }
            Result<Box> Stbl = ExactlyOne(*MinfChildren, Fcc("stbl"), "minf");
            if (!Stbl) {
                return std::unexpected(Stbl.error());
            }
            return StblBox(*Stbl);
        }

        /** stbl: one sample description and the sample tables. */
        Result<void> StblBox(const Box& StblB) {
            Result<std::vector<Box>> Children = W.Children(StblB, 5);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("stsd"), Fcc("stts"), Fcc("stsc"), Fcc("stsz"), Fcc("stco"), Fcc("co64"), Fcc("ctts"), Fcc("stss"),
                                                         Fcc("sgpd"), Fcc("sbgp"), Fcc("sdtp"), Fcc("free"), Fcc("skip")},
                                             "stbl");
                !R) {
                return R;
            }
            for (const std::uint32_t Required : {Fcc("stsd"), Fcc("stts"), Fcc("stsc"), Fcc("stsz")}) {
                if (CountOf(*Children, Required) != 1) {
                    return Bad(std::format("stbl needs exactly one '{}'", FccText(Required)));
                }
            }
            if (CountOf(*Children, Fcc("stco")) + CountOf(*Children, Fcc("co64")) != 1) {
                return Bad("stbl needs exactly one chunk offset table");
            }
            for (const Box& Child : *Children) {
                if (Result<void> R = TableBox(Child); !R) {
                    return R;
                }
            }
            return {};
        }

        /** One stbl child. */
        Result<void> TableBox(const Box& Table) {
            SampleTables& T = Facts.Tables;
            switch (Table.Type) {
                case Fcc("stsd"): return StsdBox(Table);
                case Fcc("stts"): {
                    Result<std::uint32_t> Count = TableCount(B, Table, 4, 8);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    T.TimeToSample.reserve(*Count);
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        const std::uint8_t* Entry = &B[Table.Body + 8 + Index * 8ull];
                        T.TimeToSample.emplace_back(Be32(Entry), Be32(Entry + 4));
                    }
                    return {};
                }
                case Fcc("stsc"): {
                    Result<std::uint32_t> Count = TableCount(B, Table, 4, 12);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    std::uint32_t Previous = 0;
                    T.SampleToChunk.reserve(*Count);
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        const std::uint8_t* Entry = &B[Table.Body + 8 + Index * 12ull];
                        const std::uint32_t FirstChunk = Be32(Entry);
                        const std::uint32_t PerChunk = Be32(Entry + 4);
                        if ((Index == 0 && FirstChunk != 1) || FirstChunk <= Previous || PerChunk == 0 || Be32(Entry + 8) != 1) {
                            return Bad("inconsistent stsc");
                        }
                        Previous = FirstChunk;
                        T.SampleToChunk.emplace_back(FirstChunk, PerChunk);
                    }
                    return {};
                }
                case Fcc("stsz"): {
                    if (Table.BodySize() < 12) {
                        return Bad("truncated stsz");
                    }
                    T.FixedSize = Be32(&B[Table.Body + 4]);
                    if (T.FixedSize > Mp4Limits::MaxSampleBytes) {
                        return Bad("sample larger than any AAC frame");
                    }
                    Result<std::uint32_t> Count = TableCount(B, Table, 8, T.FixedSize == 0 ? 4 : 0);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    T.SampleCount = *Count;
                    if (T.FixedSize == 0) {
                        T.Sizes.reserve(*Count);
                        for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                            T.Sizes.push_back(Be32(&B[Table.Body + 12 + Index * 4ull]));
                        }
                    }
                    return {};
                }
                case Fcc("stco"):
                case Fcc("co64"): {
                    const bool bWide = Table.Type == Fcc("co64");
                    Result<std::uint32_t> Count = TableCount(B, Table, 4, bWide ? 8 : 4);
                    if (!Count) {
                        return std::unexpected(Count.error());
                    }
                    T.ChunkOffsets.reserve(*Count);
                    for (std::uint32_t Index = 0; Index < *Count; ++Index) {
                        const std::uint8_t* Entry = &B[Table.Body + 8 + Index * (bWide ? 8ull : 4ull)];
                        T.ChunkOffsets.push_back(bWide ? Be64(Entry) : Be32(Entry));
                    }
                    return {};
                }
                default: return {}; // ctts, stss, sample groups, padding: bounded by their box, not used
            }
        }

        /** stsd: exactly one `mp4a` entry with an `esds`. */
        Result<void> StsdBox(const Box& Stsd) {
            if (Stsd.BodySize() < 8 || Be32(&B[Stsd.Body + 4]) != 1) {
                return Bad("stsd must hold exactly one sample entry");
            }
            Result<std::vector<Box>> Entries = W.Children(Stsd.Body + 8, Stsd.End, 6);
            if (!Entries) {
                return std::unexpected(Entries.error());
            }
            if (Entries->size() != 1) {
                return Bad("stsd entry count does not match its boxes");
            }
            const Box& Entry = Entries->front();
            if (Entry.Type != Fcc("mp4a")) {
                return Bad(std::format("codec '{}' is not AAC", FccText(Entry.Type)));
            }
            // SampleEntry: reserved 6, data_reference_index 2; AudioSampleEntry v0: version 2,
            // revision 2, vendor 4, channelcount 2, samplesize 2, pre_defined 2, reserved 2, samplerate 4.
            if (Entry.BodySize() < 28) {
                return Bad("truncated mp4a");
            }
            if (Be16(&B[Entry.Body + 8]) != 0) {
                return Bad("QuickTime sound description versions are not accepted");
            }
            const std::uint16_t Channels = Be16(&B[Entry.Body + 16]);
            if (Channels < 1 || Channels > 2) {
                return Bad(std::format("{} channels (1 or 2 accepted)", Channels));
            }
            Result<std::vector<Box>> Children = W.Children(Entry.Body + 28, Entry.End, 7);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("esds"), Fcc("btrt")}, "mp4a"); !R) {
                return R;
            }
            Result<Box> Esds = ExactlyOne(*Children, Fcc("esds"), "mp4a");
            if (!Esds) {
                return std::unexpected(Esds.error());
            }
            return EsdsBox(*Esds);
        }

        /** esds: ES_Descriptor → DecoderConfigDescriptor (OTI 0x40, audio) → AudioSpecificConfig. */
        Result<void> EsdsBox(const Box& Esds) {
            if (Esds.BodySize() < 4 || B[Esds.Body] != 0) {
                return Bad("esds version");
            }
            Result<std::pair<std::size_t, std::size_t>> Es = ReadDescriptor(B, Esds.Body + 4, Esds.End, 0x03);
            if (!Es) {
                return std::unexpected(Es.error());
            }
            std::size_t At = Es->first;
            if (Es->second - At < 3) {
                return Bad("esds: truncated ES_Descriptor");
            }
            const std::uint8_t Flags = B[At + 2];
            At += 3;
            if (Flags & 0x80u) { // streamDependenceFlag: dependsOn_ES_ID
                At += 2;
            }
            if (Flags & 0x40u) { // URL_Flag: an external stream
                return Bad("esds: URL streams are not accepted");
            }
            if (Flags & 0x20u) { // OCRstreamFlag
                At += 2;
            }
            if (At > Es->second) {
                return Bad("esds: truncated ES_Descriptor");
            }
            Result<std::pair<std::size_t, std::size_t>> Dcd = ReadDescriptor(B, At, Es->second, 0x04);
            if (!Dcd) {
                return std::unexpected(Dcd.error());
            }
            if (Dcd->second - Dcd->first < 13) {
                return Bad("esds: truncated DecoderConfigDescriptor");
            }
            if (B[Dcd->first] != 0x40) {
                return Bad(std::format("objectTypeIndication 0x{:02x} is not MPEG-4 audio", B[Dcd->first]));
            }
            if ((B[Dcd->first + 1] >> 2) != 0x05) {
                return Bad("esds: stream type is not audio");
            }
            Result<std::pair<std::size_t, std::size_t>> Dsi = ReadDescriptor(B, Dcd->first + 13, Dcd->second, 0x05);
            if (!Dsi) {
                return std::unexpected(Dsi.error());
            }
            const std::size_t Length = Dsi->second - Dsi->first;
            if (Length < 2 || Length > Mp4ReaderLimits::MaxAudioSpecificConfigBytes) {
                return Bad(std::format("AudioSpecificConfig of {} bytes", Length));
            }
            return AudioSpecificConfig(B.subspan(Dsi->first, Length));
        }

        /** AAC-LC (2), or HE-AAC v1 (5) over an AAC-LC core; mono or stereo. */
        Result<void> AudioSpecificConfig(const Bytes Config) {
            BitReader Reader(Config);
            const std::optional<std::uint32_t> ObjectType = Reader.Read(5);
            if (!ObjectType || (*ObjectType != 2 && *ObjectType != 5)) {
                return Bad("audioObjectType (AAC-LC or HE-AAC v1 accepted)");
            }
            Result<std::uint32_t> Rate = ReadSampleRate(Reader);
            if (!Rate) {
                return std::unexpected(Rate.error());
            }
            const std::optional<std::uint32_t> ChannelConfig = Reader.Read(4);
            if (!ChannelConfig || *ChannelConfig < 1 || *ChannelConfig > 2) {
                return Bad("channel configuration (mono or stereo accepted)");
            }
            if (*ObjectType == 5) {
                if (Result<std::uint32_t> Extension = ReadSampleRate(Reader); !Extension) {
                    return std::unexpected(Extension.error());
                }
                const std::optional<std::uint32_t> Core = Reader.Read(5);
                if (!Core || *Core != 2) {
                    return Bad("HE-AAC must sit on an AAC-LC core");
                }
            }
            Facts.Track.AudioObjectType = static_cast<std::uint8_t>(*ObjectType);
            Facts.Track.SampleRate = *Rate;
            Facts.Track.Channels = *ChannelConfig;
            Facts.Track.AudioSpecificConfig.assign(Config.begin(), Config.end());
            return {};
        }

        /** mvex: one trex for our track, optional mehd. */
        Result<void> MvexBox(const Box& Mvex) {
            Result<std::vector<Box>> Children = W.Children(Mvex, 2);
            if (!Children) {
                return std::unexpected(Children.error());
            }
            if (Result<void> R = OnlyAllowed(*Children, {Fcc("trex"), Fcc("mehd")}, "mvex"); !R) {
                return R;
            }
            Result<Box> Trex = ExactlyOne(*Children, Fcc("trex"), "mvex");
            if (!Trex) {
                return std::unexpected(Trex.error());
            }
            if (Trex->BodySize() < 24) {
                return Bad("truncated trex");
            }
            if (Be32(&B[Trex->Body + 4]) != Facts.Track.TrackId || Be32(&B[Trex->Body + 8]) != 1) {
                return Bad("trex does not describe the audio track");
            }
            Facts.TrexDuration = Be32(&B[Trex->Body + 12]);
            Facts.TrexSize = Be32(&B[Trex->Body + 16]);
            Result<std::optional<Box>> Mehd = AtMostOne(*Children, Fcc("mehd"), "mvex");
            if (!Mehd) {
                return std::unexpected(Mehd.error());
            }
            if (*Mehd) {
                const std::uint8_t Version = (*Mehd)->BodySize() > 0 ? B[(*Mehd)->Body] : 0;
                if ((*Mehd)->BodySize() < (Version == 1 ? 12u : 8u)) {
                    return Bad("truncated mehd");
                }
                Facts.FragmentDuration = Version == 1 ? Be64(&B[(*Mehd)->Body + 4]) : Be32(&B[(*Mehd)->Body + 4]);
            }
            return {};
        }

        /** The walker (owns the box budget). */
        Walker W;
        /** The moov bytes. */
        Bytes B;
        /** The result being built. */
        MoovFacts Facts;
    };

    /** Boxes that may sit between fragments and that nothing needs. */
    bool IsSkippableBetweenFragments(const std::uint32_t Type) {
        return Type == Fcc("free") || Type == Fcc("skip") || Type == Fcc("styp") || Type == Fcc("emsg") || Type == Fcc("prft");
    }
} // namespace

/** Everything the reader knows; private to this file. */
struct Mp4SampleReader::State {
    /** One `sidx` reference: a run of fragments and the media time it starts at. */
    struct Segment {
        /** Absolute offset of its first box. */
        std::uint64_t Start = 0;
        /** Absolute end (exclusive). */
        std::uint64_t End = 0;
        /** Its earliest presentation time in media units. */
        std::uint64_t Time = 0;
    };

    /** The bytes. */
    std::shared_ptr<IByteSource> Source;
    /** Source size. */
    std::uint64_t FileSize = 0;
    /** The track. */
    Mp4SampleTrack Track;
    /** trex defaults (fragments fall back on them). */
    std::uint32_t TrexDuration = 0;
    /** @copydoc TrexDuration */
    std::uint32_t TrexSize = 0;
    /** `sidx` segments, contiguous, in file order. */
    std::vector<Segment> Segments;
    /** Absolute offset of the first fragment (the first moof, or the sidx's first segment). */
    std::uint64_t FirstFragment = 0;
    /** Samples of the current fragment, or of the whole file when it isn't fragmented. */
    std::vector<Mp4Sample> Samples;
    /** Next sample to hand out. */
    std::size_t Index = 0;
    /** Offset of the next top-level box after the current fragment. */
    std::uint64_t NextBox = 0;
    /** Decode time the next fragment starts at if it has no `tfdt`. */
    std::uint64_t NextTime = 0;
    /** Top-level boxes walked (capped by Mp4Limits::MaxTopLevelBoxes per pass). */
    std::uint64_t TopLevelBoxes = 0;
    /** No more fragments. */
    bool bEnd = false;
    /** A malformed fragment was met; Next() fails until a Seek(). */
    bool bFailed = false;

    /** Parses the fragment at NextBox into Samples; false at the end of the file. */
    Result<bool> LoadFragment();
    /** Parses one moof (in memory) whose samples must lie in [MdatBody, MdatEnd). */
    Result<void> ParseMoof(Bytes Moof, std::uint64_t MoofStart, std::uint64_t MdatBody, std::uint64_t MdatEnd);
    /** Builds Samples from the moov's sample tables (non-fragmented files). */
    Result<void> BuildFromTables(const SampleTables& Tables, const std::vector<std::pair<std::uint64_t, std::uint64_t>>& Mdats);
};

Result<bool> Mp4SampleReader::State::LoadFragment() {
    Samples.clear();
    Index = 0;
    while (NextBox < FileSize) {
        if (++TopLevelBoxes > Mp4Limits::MaxTopLevelBoxes) {
            return Bad("too many top-level boxes");
        }
        Result<TopBox> Top = ReadTopBox(*Source, NextBox, FileSize);
        if (!Top) {
            return std::unexpected(Top.error());
        }
        if (IsSkippableBetweenFragments(Top->Type)) {
            NextBox = Top->End;
            continue;
        }
        if (Top->Type != Fcc("moof")) {
            return Bad(std::format("unexpected '{}' box between fragments", FccText(Top->Type)));
        }
        if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxMoofBytes) {
            return Bad("moof too large");
        }
        Result<std::vector<std::uint8_t>> Moof = ReadWhole(*Source, *Top);
        if (!Moof) {
            return std::unexpected(Moof.error());
        }
        Result<TopBox> Mdat = ReadTopBox(*Source, Top->End, FileSize);
        if (!Mdat) {
            return std::unexpected(Mdat.error());
        }
        if (Mdat->Type != Fcc("mdat")) {
            return Bad("moof not followed by its mdat");
        }
        if (Result<void> Parsed = ParseMoof(*Moof, Top->Start, Mdat->Body, Mdat->End); !Parsed) {
            Samples.clear();
            return std::unexpected(Parsed.error());
        }
        NextBox = Mdat->End;
        return true;
    }
    return false;
}

Result<void> Mp4SampleReader::State::ParseMoof(const Bytes Moof, const std::uint64_t MoofStart, const std::uint64_t MdatBody, const std::uint64_t MdatEnd) {
    Walker W(Moof);
    Result<std::vector<Box>> Children = W.Children(8, Moof.size(), 1);
    if (!Children) {
        return std::unexpected(Children.error());
    }
    if (Result<void> R = OnlyAllowed(*Children, {Fcc("mfhd"), Fcc("traf")}, "moof"); !R) {
        return R;
    }
    if (CountOf(*Children, Fcc("mfhd")) > 1) {
        return Bad("duplicate mfhd");
    }
    Result<Box> Traf = ExactlyOne(*Children, Fcc("traf"), "moof");
    if (!Traf) {
        return std::unexpected(Traf.error());
    }
    Result<std::vector<Box>> TrafChildren = W.Children(*Traf, 2);
    if (!TrafChildren) {
        return std::unexpected(TrafChildren.error());
    }
    // No senc/saiz/saio (encryption): plain AAC only.
    if (Result<void> R = OnlyAllowed(*TrafChildren, {Fcc("tfhd"), Fcc("tfdt"), Fcc("trun"), Fcc("sbgp"), Fcc("sgpd"), Fcc("free"), Fcc("skip")}, "traf"); !R) {
        return R;
    }
    if (TrafChildren->empty() || TrafChildren->front().Type != Fcc("tfhd") || CountOf(*TrafChildren, Fcc("tfhd")) != 1) {
        return Bad("traf must start with its one tfhd");
    }
    const std::size_t Truns = CountOf(*TrafChildren, Fcc("trun"));
    if (Truns < 1 || Truns > static_cast<std::size_t>(Mp4Limits::MaxTrunsPerTraf)) {
        return Bad(std::format("{} trun boxes in a fragment", Truns));
    }

    // tfhd: version/flags, track_ID, then the optional fields its flags announce, in order.
    const Box& Tfhd = TrafChildren->front();
    if (Tfhd.BodySize() < 8) {
        return Bad("truncated tfhd");
    }
    const std::uint32_t TfhdFlags = Be24(&Moof[Tfhd.Body + 1]);
    if (Be32(&Moof[Tfhd.Body + 4]) != Track.TrackId) {
        return Bad("fragment for another track");
    }
    if (TfhdFlags & 0x010000u) {
        return Bad("empty-duration fragment");
    }
    const std::size_t Needed = 8 + ((TfhdFlags & 0x01u) ? 8u : 0u) + ((TfhdFlags & 0x02u) ? 4u : 0u) + ((TfhdFlags & 0x08u) ? 4u : 0u) +
                               ((TfhdFlags & 0x10u) ? 4u : 0u) + ((TfhdFlags & 0x20u) ? 4u : 0u);
    if (Tfhd.BodySize() < Needed) {
        return Bad("tfhd shorter than its flags");
    }
    std::size_t Field = Tfhd.Body + 8;
    std::uint64_t Base = MoofStart; // default-base-is-moof, and the rule for a lone traf without a base
    if (TfhdFlags & 0x01u) {
        Base = Be64(&Moof[Field]);
        if (Base > FileSize) {
            return Bad("base data offset past the end of the file");
        }
        Field += 8;
    }
    if (TfhdFlags & 0x02u) {
        if (Be32(&Moof[Field]) != 1) {
            return Bad("fragment names a missing sample description");
        }
        Field += 4;
    }
    std::uint32_t DefaultDuration = TrexDuration;
    if (TfhdFlags & 0x08u) {
        DefaultDuration = Be32(&Moof[Field]);
        Field += 4;
    }
    std::uint32_t DefaultSize = TrexSize;
    if (TfhdFlags & 0x10u) {
        DefaultSize = Be32(&Moof[Field]);
    }

    std::uint64_t Time = NextTime;
    Result<std::optional<Box>> Tfdt = AtMostOne(*TrafChildren, Fcc("tfdt"), "traf");
    if (!Tfdt) {
        return std::unexpected(Tfdt.error());
    }
    if (*Tfdt) {
        const Box& T = **Tfdt;
        const std::uint8_t Version = T.BodySize() > 0 ? Moof[T.Body] : 0;
        if (T.BodySize() < (Version == 1 ? 12u : 8u)) {
            return Bad("truncated tfdt");
        }
        Time = Version == 1 ? Be64(&Moof[T.Body + 4]) : Be32(&Moof[T.Body + 4]);
    }
    if (Time > Mp4ReaderLimits::MaxMediaTime) {
        return Bad("fragment decode time out of range");
    }

    std::vector<Mp4Sample> Out;
    std::uint64_t Next = Base; // where a trun without data_offset starts
    std::uint64_t Total = 0;
    for (const Box& Trun : *TrafChildren) {
        if (Trun.Type != Fcc("trun")) {
            continue;
        }
        if (Trun.BodySize() < 8) {
            return Bad("truncated trun");
        }
        const std::uint32_t Flags = Be24(&Moof[Trun.Body + 1]);
        const std::uint32_t Count = Be32(&Moof[Trun.Body + 4]);
        const std::size_t Fixed = 8 + ((Flags & 0x001u) ? 4u : 0u) + ((Flags & 0x004u) ? 4u : 0u);
        const std::size_t PerSample = ((Flags & 0x100u) ? 4u : 0u) + ((Flags & 0x200u) ? 4u : 0u) + ((Flags & 0x400u) ? 4u : 0u) + ((Flags & 0x800u) ? 4u : 0u);
        Total += Count;
        if (Total > Mp4ReaderLimits::MaxSamplesPerFragment) {
            return Bad("too many samples in a fragment");
        }
        if (Trun.BodySize() < Fixed || static_cast<std::uint64_t>(Count) * PerSample > Trun.BodySize() - Fixed) {
            return Bad(std::format("trun sample count {} is larger than the box", Count));
        }
        std::uint64_t Position = Next;
        if (Flags & 0x001u) {
            const auto DataOffset = static_cast<std::int32_t>(Be32(&Moof[Trun.Body + 8]));
            if (DataOffset < 0 && static_cast<std::uint64_t>(-static_cast<std::int64_t>(DataOffset)) > Base) {
                return Bad("trun data offset before the file start");
            }
            Position = DataOffset < 0 ? Base - static_cast<std::uint64_t>(-static_cast<std::int64_t>(DataOffset)) : Base + static_cast<std::uint64_t>(DataOffset);
        }
        // Per-sample fields, in order: duration, size, flags, composition offset.
        const std::size_t SizeAt = (Flags & 0x100u) ? 4u : 0u;
        Out.reserve(static_cast<std::size_t>(Total));
        for (std::uint32_t Sample = 0; Sample < Count; ++Sample) {
            const std::size_t Entry = Trun.Body + Fixed + Sample * PerSample;
            const std::uint32_t Duration = (Flags & 0x100u) ? Be32(&Moof[Entry]) : DefaultDuration;
            const std::uint32_t Size = (Flags & 0x200u) ? Be32(&Moof[Entry + SizeAt]) : DefaultSize;
            if (Duration == 0) {
                return Bad("sample without a duration");
            }
            if (Size == 0 || Size > Mp4Limits::MaxSampleBytes) {
                return Bad(std::format("sample of {} bytes", Size));
            }
            // Position ≤ FileSize + 2^31 here and Size ≤ 16 KiB, so neither sum can wrap.
            if (Position < MdatBody || Position + Size > MdatEnd) {
                return Bad("fragment samples lie outside their mdat");
            }
            Out.push_back(Mp4Sample{Position, Size, Time, Duration});
            Position += Size;
            Time += Duration; // ≤ 2^62 + 2^16 · 2^32: no wrap
        }
        Next = Position;
    }
    if (Total == 0) {
        return Bad("fragment without samples");
    }
    if (Time > Mp4ReaderLimits::MaxMediaTime) {
        return Bad("fragment decode time out of range");
    }
    NextTime = Time;
    Samples = std::move(Out);
    return {};
}

Result<void> Mp4SampleReader::State::BuildFromTables(const SampleTables& T, const std::vector<std::pair<std::uint64_t, std::uint64_t>>& Mdats) {
    if (T.SampleCount == 0) {
        return Bad("no samples");
    }
    if (T.SampleCount > Mp4ReaderLimits::MaxSamplesInMoov) {
        return Bad(std::format("{} samples in the sample tables", T.SampleCount));
    }
    if (T.SampleToChunk.empty() || T.ChunkOffsets.empty()) {
        return Bad("sample tables without chunks");
    }
    // Durations from stts: the counts must add up to exactly the stsz count.
    std::vector<std::uint32_t> Durations;
    Durations.reserve(T.SampleCount);
    for (const auto& [Count, Delta] : T.TimeToSample) {
        if (Count > T.SampleCount - Durations.size()) {
            return Bad("stts holds more samples than stsz");
        }
        if (Delta == 0 && Count > 0) {
            return Bad("sample without a duration");
        }
        Durations.insert(Durations.end(), Count, Delta);
    }
    if (Durations.size() != T.SampleCount) {
        return Bad("stts and stsz disagree on the sample count");
    }
    Samples.clear();
    Samples.reserve(T.SampleCount);
    std::uint64_t Time = 0;
    std::size_t Run = 0;
    for (std::size_t Chunk = 0; Chunk < T.ChunkOffsets.size(); ++Chunk) {
        while (Run + 1 < T.SampleToChunk.size() && T.SampleToChunk[Run + 1].first <= Chunk + 1) {
            ++Run;
        }
        const std::uint32_t PerChunk = T.SampleToChunk[Run].second;
        if (PerChunk > T.SampleCount - Samples.size()) {
            return Bad("stsc maps more samples than stsz holds");
        }
        const std::uint64_t ChunkStart = T.ChunkOffsets[Chunk];
        if (ChunkStart > FileSize) {
            return Bad("chunk offset past the end of the file");
        }
        std::uint64_t Position = ChunkStart;
        for (std::uint32_t InChunk = 0; InChunk < PerChunk; ++InChunk) {
            const std::size_t Number = Samples.size();
            const std::uint32_t Size = T.FixedSize != 0 ? T.FixedSize : T.Sizes[Number];
            if (Size == 0 || Size > Mp4Limits::MaxSampleBytes) {
                return Bad(std::format("sample of {} bytes", Size));
            }
            Samples.push_back(Mp4Sample{Position, Size, Time, Durations[Number]});
            Position += Size; // ≤ FileSize + 2^19 · 2^14
            Time += Durations[Number]; // ≤ 2^19 · 2^32
        }
        const bool bInside = std::any_of(Mdats.begin(), Mdats.end(), [&](const auto& M) { return ChunkStart >= M.first && Position <= M.second; });
        if (!bInside) {
            return Bad("chunk lies outside every mdat");
        }
    }
    if (Samples.size() != T.SampleCount) {
        return Bad("stsc maps fewer samples than stsz holds");
    }
    Track.Duration = Time;
    return {};
}

Mp4SampleReader::Mp4SampleReader(std::unique_ptr<State> InState) : S(std::move(InState)) {}

Mp4SampleReader::~Mp4SampleReader() = default;

const Mp4SampleTrack& Mp4SampleReader::GetTrack() const { return S->Track; }

Result<std::unique_ptr<Mp4SampleReader>> Mp4SampleReader::Open(std::shared_ptr<IByteSource> Source) {
    if (!Source) {
        return MakeError(ErrorCode::InvalidArgument, "no byte source");
    }
    const std::optional<std::uint64_t> Size = Source->Size();
    if (!Size || *Size < 16) {
        return Bad("stream size unknown or too small");
    }
    auto St = std::make_unique<State>();
    St->Source = std::move(Source);
    St->FileSize = *Size;
    IByteSource& In = *St->Source;
    const std::uint64_t FileSize = *Size;

    std::optional<MoovFacts> Moov;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> Mdats; // body ranges, non-fragmented files
    bool bSawFtyp = false;
    bool bFragmentsStart = false;
    std::uint64_t Pos = 0;
    std::uint64_t Boxes = 0;
    while (Pos < FileSize && !bFragmentsStart) {
        if (++Boxes > Mp4Limits::MaxTopLevelBoxes) {
            return Bad("too many top-level boxes");
        }
        Result<TopBox> Top = ReadTopBox(In, Pos, FileSize);
        if (!Top) {
            return std::unexpected(Top.error());
        }
        if (!bSawFtyp && Top->Type != Fcc("ftyp")) {
            return Bad("the file does not start with ftyp");
        }
        switch (Top->Type) {
            case Fcc("ftyp"):
                if (bSawFtyp || Top->End - Top->Start > Mp4Limits::MaxTypeBoxBytes) {
                    return Bad("bad ftyp");
                }
                bSawFtyp = true;
                break;
            case Fcc("moov"): {
                if (Moov) {
                    return Bad("two moov boxes");
                }
                if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxMoovBytes) {
                    return Bad("moov too large");
                }
                Result<std::vector<std::uint8_t>> Buffer = ReadWhole(In, *Top);
                if (!Buffer) {
                    return std::unexpected(Buffer.error());
                }
                Result<MoovFacts> Facts = MoovParser(*Buffer).Run();
                if (!Facts) {
                    return std::unexpected(Facts.error());
                }
                Moov = std::move(*Facts);
                break;
            }
            case Fcc("sidx"): {
                if (!Moov || !Moov->Track.bFragmented) {
                    return Bad("sidx out of place");
                }
                if (Top->Body != Top->Start + 8 || Top->End - Top->Start > Mp4Limits::MaxSidxBytes) {
                    return Bad("sidx too large");
                }
                Result<std::vector<std::uint8_t>> Buffer = ReadWhole(In, *Top);
                if (!Buffer) {
                    return std::unexpected(Buffer.error());
                }
                const std::vector<std::uint8_t>& B = *Buffer;
                constexpr std::size_t Body = 8;
                if (B.size() < Body + 4) {
                    return Bad("truncated sidx");
                }
                const std::uint8_t Version = B[Body];
                // version/flags, reference_ID, timescale, earliest time + first offset, reserved + count.
                const std::size_t Fixed = 4 + 4 + 4 + (Version == 0 ? 8u : 16u) + 4;
                if (B.size() < Body + Fixed) {
                    return Bad("truncated sidx");
                }
                const std::uint32_t SidxTimescale = Be32(&B[Body + 8]);
                if (SidxTimescale == 0) {
                    return Bad("sidx timescale 0");
                }
                const std::uint64_t Earliest = Version == 0 ? Be32(&B[Body + 12]) : Be64(&B[Body + 12]);
                const std::uint64_t FirstOffset = Version == 0 ? Be32(&B[Body + 16]) : Be64(&B[Body + 20]);
                const std::uint16_t Count = Be16(&B[Body + Fixed - 2]);
                if (Count == 0 || static_cast<std::size_t>(Count) * 12 > B.size() - Body - Fixed) {
                    return Bad("sidx reference count does not fit the box");
                }
                if (FirstOffset > FileSize - Top->End) {
                    return Bad("sidx points past the end of the file");
                }
                if (Earliest > Mp4ReaderLimits::MaxMediaTime) {
                    return Bad("sidx time out of range");
                }
                std::uint64_t At = Top->End + FirstOffset;
                std::uint64_t SidxTime = Earliest;
                St->FirstFragment = At;
                for (std::uint16_t Index = 0; Index < Count; ++Index) {
                    const std::uint8_t* Entry = &B[Body + Fixed + Index * 12ull];
                    const std::uint32_t Word = Be32(Entry);
                    if (Word & 0x8000'0000u) {
                        return Bad("hierarchical sidx is not accepted");
                    }
                    const std::uint32_t Referenced = Word & 0x7FFF'FFFFu;
                    if (Referenced < 16 || Referenced > FileSize - At) {
                        return Bad("sidx segment runs past the end of the file");
                    }
                    const std::optional<std::uint64_t> MediaTime = ScaleTime(SidxTime, SidxTimescale, Moov->Track.Timescale);
                    if (!MediaTime) {
                        return Bad("sidx time out of range");
                    }
                    St->Segments.push_back(State::Segment{At, At + Referenced, *MediaTime});
                    At += Referenced;
                    SidxTime += Be32(Entry + 4); // subsegment_duration; SidxTime ≤ 2^62 before, so no wrap
                    if (SidxTime > Mp4ReaderLimits::MaxMediaTime) {
                        return Bad("sidx time out of range");
                    }
                }
                const std::optional<std::uint64_t> End = ScaleTime(SidxTime, SidxTimescale, Moov->Track.Timescale);
                if (!End) {
                    return Bad("sidx time out of range");
                }
                Moov->Track.Duration = *End;
                Moov->Track.bIndexed = true;
                bFragmentsStart = true;
                break;
            }
            case Fcc("moof"):
                if (!Moov || !Moov->Track.bFragmented) {
                    return Bad("moof without a fragmented moov");
                }
                St->FirstFragment = Top->Start;
                bFragmentsStart = true;
                break;
            case Fcc("mdat"):
                if (Moov && Moov->Track.bFragmented) {
                    return Bad("mdat without a moof");
                }
                Mdats.emplace_back(Top->Body, Top->End);
                break;
            case Fcc("free"):
            case Fcc("skip"):
            case Fcc("wide"):
            case Fcc("meta"):
            case Fcc("uuid"):
            case Fcc("styp"):
                break;
            default: return Bad(std::format("unexpected top-level '{}' box", FccText(Top->Type)));
        }
        if (!bFragmentsStart) {
            Pos = Top->End;
        }
    }
    if (!Moov) {
        return Bad("no moov box");
    }
    St->Track = std::move(Moov->Track);
    St->TrexDuration = Moov->TrexDuration;
    St->TrexSize = Moov->TrexSize;
    if (Moov->RawEditMediaTime <= static_cast<std::uint64_t>(St->Track.Timescale) * 10) {
        St->Track.EditMediaTime = Moov->RawEditMediaTime; // more than 10 s of "priming" is not priming
    }
    if (St->Track.bFragmented) {
        if (!bFragmentsStart) {
            return Bad("fragmented file without fragments");
        }
        if (!Moov->Tables.ChunkOffsets.empty() || Moov->Tables.SampleCount != 0) {
            return Bad("fragmented file with samples in moov");
        }
        if (!St->Track.bIndexed) {
            if (Moov->FragmentDuration != 0) {
                St->Track.Duration = ScaleTime(Moov->FragmentDuration, Moov->MovieTimescale, St->Track.Timescale).value_or(0);
            } else {
                St->Track.Duration = Moov->MediaDuration;
            }
        }
        St->NextBox = St->FirstFragment;
        St->NextTime = St->Segments.empty() ? 0 : St->Segments.front().Time;
    } else {
        if (Mdats.empty()) {
            return Bad("no mdat box");
        }
        if (Result<void> Built = St->BuildFromTables(Moov->Tables, Mdats); !Built) {
            return std::unexpected(Built.error());
        }
    }
    return std::unique_ptr<Mp4SampleReader>(new Mp4SampleReader(std::move(St)));
}

Result<bool> Mp4SampleReader::Next(Mp4Sample& Sample, std::vector<std::uint8_t>& Payload) {
    State& St = *S;
    if (St.bFailed) {
        return Bad("the stream failed earlier");
    }
    if (St.Track.bFragmented) {
        St.TopLevelBoxes = 0; // the box budget is per walk, and a walk ends at each fragment
        while (St.Index >= St.Samples.size()) {
            if (St.bEnd) {
                return false;
            }
            Result<bool> Loaded = St.LoadFragment();
            if (!Loaded) {
                St.bFailed = true;
                return std::unexpected(Loaded.error());
            }
            if (!*Loaded) {
                St.bEnd = true;
                return false;
            }
        }
    } else if (St.Index >= St.Samples.size()) {
        return false;
    }
    Sample = St.Samples[St.Index];
    Payload.resize(Sample.Size);
    if (Result<void> Read = ReadExact(*St.Source, Sample.Offset, Payload); !Read) {
        St.bFailed = true;
        return std::unexpected(Read.error());
    }
    ++St.Index;
    return true;
}

Result<std::uint64_t> Mp4SampleReader::Seek(const std::uint64_t MediaTime) {
    State& St = *S;
    St.bFailed = false;
    const auto PlaysAfter = [](const std::uint64_t Target, const Mp4Sample& Sample) { return Target < Sample.DecodeTime + Sample.Duration; };
    if (!St.Track.bFragmented) {
        const auto It = std::upper_bound(St.Samples.begin(), St.Samples.end(), MediaTime, PlaysAfter);
        St.Index = static_cast<std::size_t>(It - St.Samples.begin());
        return St.Index < St.Samples.size() ? St.Samples[St.Index].DecodeTime : St.Track.Duration;
    }

    // Start from the last segment that begins at or before the target (or the first fragment).
    std::size_t Segment = 0;
    if (!St.Segments.empty()) {
        const auto It = std::upper_bound(St.Segments.begin(), St.Segments.end(), MediaTime, [](const std::uint64_t T, const State::Segment& Seg) { return T < Seg.Time; });
        Segment = It == St.Segments.begin() ? 0 : static_cast<std::size_t>(It - St.Segments.begin()) - 1;
    }
    // The sidx times only pick a starting point: the tfdt times decide. If the chosen segment
    // starts after the target, step back (a few segments at most, then accept the later start).
    for (int StepBack = 0;; ++StepBack) {
        St.NextBox = St.Segments.empty() ? St.FirstFragment : St.Segments[Segment].Start;
        St.NextTime = St.Segments.empty() ? 0 : St.Segments[Segment].Time;
        St.bEnd = false;
        St.TopLevelBoxes = 0;
        Result<bool> Loaded = St.LoadFragment();
        if (!Loaded) {
            St.bFailed = true;
            return std::unexpected(Loaded.error());
        }
        if (!*Loaded) {
            St.bEnd = true;
            return St.NextTime;
        }
        if (MediaTime < St.Samples.front().DecodeTime && Segment > 0 && StepBack < 4) {
            --Segment;
            continue;
        }
        break;
    }
    // Walk forward fragment by fragment (headers only) until one holds the target.
    while (true) {
        const Mp4Sample& Last = St.Samples.back();
        if (MediaTime < Last.DecodeTime + Last.Duration) {
            const auto It = std::upper_bound(St.Samples.begin(), St.Samples.end(), MediaTime, PlaysAfter);
            St.Index = static_cast<std::size_t>(It - St.Samples.begin());
            return St.Samples[St.Index].DecodeTime;
        }
        Result<bool> Loaded = St.LoadFragment();
        if (!Loaded) {
            St.bFailed = true;
            return std::unexpected(Loaded.error());
        }
        if (!*Loaded) {
            St.bEnd = true;
            return St.NextTime;
        }
    }
}

} // namespace unsignedhx
