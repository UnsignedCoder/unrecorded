#include "engine/Public/Audio/Mp4EditList.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>
#include <vector>

namespace unsignedhx {

namespace {
    std::uint32_t Be32(const std::uint8_t* P) {
        return (std::uint32_t{P[0]} << 24) | (std::uint32_t{P[1]} << 16) | (std::uint32_t{P[2]} << 8) | std::uint32_t{P[3]};
    }
    std::uint64_t Be64(const std::uint8_t* P) {
        return (std::uint64_t{Be32(P)} << 32) | Be32(P + 4);
    }

    /** One box inside a buffer: [Body, End) relative to the buffer. */
    struct Box {
        std::string_view Type;
        std::size_t Start = 0;
        std::size_t Body = 0;
        std::size_t End = 0;
    };

    /** Iterates the boxes in Buffer[Begin, End); stops at the first malformed one. */
    template <typename Fn>
    void ForEachBox(const std::vector<std::uint8_t>& Buffer, std::size_t Begin, const std::size_t End, Fn&& Visit) {
        while (Begin + 8 <= End) {
            std::uint64_t Size = Be32(&Buffer[Begin]);
            std::size_t Header = 8;
            if (Size == 1) {
                if (Begin + 16 > End) {
                    return;
                }
                Size = Be64(&Buffer[Begin + 8]);
                Header = 16;
            } else if (Size == 0) {
                Size = End - Begin; // to the end of the parent
            }
            if (Size < Header || Size > End - Begin) {
                return;
            }
            const Box Current{std::string_view(reinterpret_cast<const char*>(&Buffer[Begin + 4]), 4), Begin, Begin + Header,
                              Begin + static_cast<std::size_t>(Size)};
            if (!Visit(Current)) {
                return;
            }
            Begin = Current.End;
        }
    }

    /** First child of the given type, if any. */
    std::optional<Box> Child(const std::vector<std::uint8_t>& Buffer, const Box& Parent, const std::string_view Type) {
        std::optional<Box> Found;
        ForEachBox(Buffer, Parent.Body, Parent.End, [&](const Box& B) {
            if (B.Type == Type) {
                Found = B;
                return false;
            }
            return true;
        });
        return Found;
    }
} // namespace

std::optional<Mp4EditList> Mp4EditList::Find(IByteSource& Source) {
    // 1. Locate the top-level moov among the first few boxes (YouTube: ftyp, moov, sidx, moof...).
    std::uint64_t Offset = 0;
    std::optional<std::pair<std::uint64_t, std::uint64_t>> Moov; // offset, size
    for (int Index = 0; Index < 8 && !Moov; ++Index) {
        std::array<std::byte, 16> Head{};
        const Result<std::size_t> Got = Source.ReadAt(Offset, Head);
        if (!Got || *Got < 8) {
            return std::nullopt;
        }
        const auto* P = reinterpret_cast<const std::uint8_t*>(Head.data());
        std::uint64_t Size = Be32(P);
        if (Size == 1) {
            if (*Got < 16) {
                return std::nullopt;
            }
            Size = Be64(P + 8);
        }
        if (Size < 8) {
            return std::nullopt; // size 0 ("to end of file") or malformed: nothing useful follows
        }
        const std::string_view Type(reinterpret_cast<const char*>(P + 4), 4);
        if (Type == "moov") {
            Moov = std::make_pair(Offset, Size);
        } else if (Type == "moof" || Type == "mdat") {
            return std::nullopt; // media before any moov: not a file we patch
        }
        Offset += Size;
    }
    if (!Moov || Moov->second > MaxMoovBytes) {
        return std::nullopt;
    }

    // 2. Read the whole moov and walk trak -> (edts -> elst, mdia -> hdlr/mdhd).
    std::vector<std::uint8_t> Buffer(static_cast<std::size_t>(Moov->second));
    const Result<std::size_t> Got = Source.ReadAt(Moov->first, std::as_writable_bytes(std::span(Buffer)));
    if (!Got || *Got != Buffer.size()) {
        return std::nullopt;
    }
    std::optional<Mp4EditList> Out;
    const Box MoovBox{"moov", 0, Be32(Buffer.data()) == 1 ? 16u : 8u, Buffer.size()};
    ForEachBox(Buffer, MoovBox.Body, MoovBox.End, [&](const Box& Trak) {
        if (Trak.Type != "trak") {
            return true;
        }
        const std::optional<Box> Mdia = Child(Buffer, Trak, "mdia");
        if (!Mdia) {
            return true;
        }
        // Audio tracks only: hdlr handler_type "soun" (version/flags 4, pre_defined 4, then type).
        if (const std::optional<Box> Hdlr = Child(Buffer, *Mdia, "hdlr"); !Hdlr || Hdlr->Body + 12 > Hdlr->End ||
                                                                       std::memcmp(&Buffer[Hdlr->Body + 8], "soun", 4) != 0) {
            return true;
        }
        const std::optional<Box> Mdhd = Child(Buffer, *Mdia, "mdhd");
        const std::optional<Box> Edts = Child(Buffer, Trak, "edts");
        if (!Mdhd || !Edts) {
            return false; // the first audio track decides
        }
        const std::optional<Box> Elst = Child(Buffer, *Edts, "elst");
        if (!Elst || Elst->Body + 8 > Elst->End) {
            return false;
        }
        const std::uint8_t Version = Buffer[Elst->Body];
        const std::uint32_t Entries = Be32(&Buffer[Elst->Body + 4]);
        const std::size_t EntryBytes = Version == 1 ? 20 : 12;
        if (Entries == 0 || Elst->Body + 8 + EntryBytes > Elst->End) {
            return false;
        }
        // The first entry's media_time: an empty edit (-1) or 0 needs no handling.
        const std::uint8_t* First = &Buffer[Elst->Body + 8];
        const std::uint64_t MediaTimeRaw = Version == 1 ? Be64(First + 8) : Be32(First + 4);
        const bool bEmptyEdit = Version == 1 ? MediaTimeRaw == ~0ull : MediaTimeRaw == 0xFFFF'FFFFull;
        // mdhd: version/flags 4, then (v0) creation 4, modification 4, timescale 4; (v1) 8, 8, 4.
        // Bounds first: an empty mdhd at the end of the moov has Body == End == Buffer.size()
        // (ADR-0238; the decoder's MP4 gate rejects it earlier, this function doesn't rely on that).
        if (Mdhd->Body + 4 > Mdhd->End) {
            return false;
        }
        const std::uint8_t MdhdVersion = Buffer[Mdhd->Body];
        const std::size_t TimescaleAt = Mdhd->Body + (MdhdVersion == 1 ? 20 : 12);
        if (TimescaleAt + 4 > Mdhd->End || bEmptyEdit || MediaTimeRaw == 0) {
            return false;
        }
        const std::uint32_t Timescale = Be32(&Buffer[TimescaleAt]);
        if (Timescale == 0 || MediaTimeRaw > static_cast<std::uint64_t>(Timescale) * 10) {
            return false; // more than 10 s of "priming" is not an encoder delay; leave it alone
        }
        Out = Mp4EditList{Moov->first + Edts->Start + 4, MediaTimeRaw, Timescale};
        return false;
    });
    return Out;
}

std::int64_t Mp4EditList::Priming100ns() const {
    if (Timescale == 0) {
        return 0;
    }
    // Find caps MediaTime at 10 s of the timescale, so this cannot overflow.
    return static_cast<std::int64_t>((MediaTime * 10'000'000ull + Timescale / 2) / Timescale);
}

std::uint64_t Mp4EditList::FramesIn100ns(const std::int64_t Span100ns, const std::uint32_t SampleRate) {
    if (Span100ns <= 0 || SampleRate == 0) {
        return 0;
    }
    return (static_cast<std::uint64_t>(Span100ns) * SampleRate + 5'000'000ull) / 10'000'000ull;
}

EditListMaskSource::EditListMaskSource(std::shared_ptr<IByteSource> InInner, const std::uint64_t InEdtsTypeOffset)
    : Inner(std::move(InInner)), TypeOffsets{InEdtsTypeOffset} {}

EditListMaskSource::EditListMaskSource(std::shared_ptr<IByteSource> InInner, std::vector<std::uint64_t> InTypeOffsets)
    : Inner(std::move(InInner)), TypeOffsets(std::move(InTypeOffsets)) {}

Result<std::size_t> EditListMaskSource::ReadAt(const std::uint64_t Offset, const std::span<std::byte> Out) {
    Result<std::size_t> Got = Inner->ReadAt(Offset, Out);
    if (!Got) {
        return Got;
    }
    static constexpr char Free[4] = {'f', 'r', 'e', 'e'};
    for (const std::uint64_t TypeOffset : TypeOffsets) {
        for (std::uint64_t Index = 0; Index < 4; ++Index) {
            const std::uint64_t At = TypeOffset + Index;
            if (At >= Offset && At < Offset + *Got) {
                Out[static_cast<std::size_t>(At - Offset)] = static_cast<std::byte>(Free[Index]);
            }
        }
    }
    return Got;
}

std::optional<std::uint64_t> EditListMaskSource::Size() const {
    return Inner->Size();
}

} // namespace unsignedhx
