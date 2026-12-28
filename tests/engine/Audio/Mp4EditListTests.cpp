#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "engine/Public/Audio/Mp4EditList.h"

using namespace unsignedhx;

namespace {
    /** In-memory source; optionally returns short reads to exercise chunk edges. */
    class BytesSource final : public IByteSource {
    public:
        explicit BytesSource(std::vector<std::uint8_t> In, std::size_t InMaxRead = 0) : Bytes(std::move(In)), MaxRead(InMaxRead) {}
        Result<std::size_t> ReadAt(std::uint64_t Offset, std::span<std::byte> Out) override {
            if (Offset >= Bytes.size()) {
                return std::size_t{0};
            }
            std::size_t N = std::min<std::size_t>(Out.size(), Bytes.size() - static_cast<std::size_t>(Offset));
            if (MaxRead) {
                N = std::min(N, MaxRead);
            }
            std::memcpy(Out.data(), Bytes.data() + Offset, N);
            return N;
        }
        std::optional<std::uint64_t> Size() const override { return Bytes.size(); }
        std::vector<std::uint8_t> Bytes;
        std::size_t MaxRead;
    };

    void Put32(std::vector<std::uint8_t>& B, std::uint32_t V) {
        for (int Shift = 24; Shift >= 0; Shift -= 8) {
            B.push_back(static_cast<std::uint8_t>(V >> Shift));
        }
    }
    void Put64(std::vector<std::uint8_t>& B, std::uint64_t V) {
        Put32(B, static_cast<std::uint32_t>(V >> 32));
        Put32(B, static_cast<std::uint32_t>(V));
    }
    std::vector<std::uint8_t> MakeBox(const char* Type, const std::vector<std::uint8_t>& Body) {
        std::vector<std::uint8_t> B;
        Put32(B, static_cast<std::uint32_t>(Body.size() + 8));
        B.insert(B.end(), Type, Type + 4);
        B.insert(B.end(), Body.begin(), Body.end());
        return B;
    }
    std::vector<std::uint8_t> Join(std::initializer_list<std::vector<std::uint8_t>> Parts) {
        std::vector<std::uint8_t> Out;
        for (const auto& P : Parts) {
            Out.insert(Out.end(), P.begin(), P.end());
        }
        return Out;
    }

    /** ftyp + moov(trak(edts(elst), mdia(hdlr, mdhd))) + moof, like a YouTube art track. */
    std::vector<std::uint8_t> MakeFile(const char* Handler, std::uint64_t MediaTime, bool bElstV1 = false, bool bWithEdts = true) {
        std::vector<std::uint8_t> Elst;
        Elst.push_back(bElstV1 ? 1 : 0);
        Elst.insert(Elst.end(), {0, 0, 0});
        Put32(Elst, 1); // entry count
        if (bElstV1) {
            Put64(Elst, 7285091);
            Put64(Elst, MediaTime);
        } else {
            Put32(Elst, 7285091);
            Put32(Elst, static_cast<std::uint32_t>(MediaTime));
        }
        Put32(Elst, 0x00010000); // rate 1.0
        std::vector<std::uint8_t> Hdlr = {0, 0, 0, 0, 0, 0, 0, 0};
        Hdlr.insert(Hdlr.end(), Handler, Handler + 4);
        Hdlr.resize(Hdlr.size() + 12, 0);
        std::vector<std::uint8_t> Mdhd = {0, 0, 0, 0};
        Put32(Mdhd, 0);
        Put32(Mdhd, 0);
        Put32(Mdhd, 44100); // timescale
        Put32(Mdhd, 7285091);
        Put32(Mdhd, 0);
        const auto Mdia = MakeBox("mdia", Join({MakeBox("hdlr", Hdlr), MakeBox("mdhd", Mdhd)}));
        const auto Trak = bWithEdts ? MakeBox("trak", Join({MakeBox("edts", MakeBox("elst", Elst)), Mdia})) : MakeBox("trak", Mdia);
        return Join({MakeBox("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0}), MakeBox("moov", Trak), MakeBox("moof", {0, 0, 0, 0})});
    }
} // namespace

// 2026-11-26: Media Foundation returned no samples for fragmented MP4 with an edit list, so
// every YouTube Music album track was skipped. The decoder hides edts and drops the priming.
TEST(Mp4EditList, FindsTheAudioTracksPrimingAndTheEdtsOffset) {
    const std::vector<std::uint8_t> File = MakeFile("soun", 1600);
    BytesSource Source(File);
    const std::optional<Mp4EditList> Edit = Mp4EditList::Find(Source);
    ASSERT_TRUE(Edit);
    EXPECT_EQ(Edit->MediaTime, 1600u);
    EXPECT_EQ(Edit->Timescale, 44100u);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(&File[Edit->EdtsTypeOffset]), 4), "edts");

    BytesSource V1(MakeFile("soun", 2112, /*bElstV1*/ true));
    const std::optional<Mp4EditList> Edit1 = Mp4EditList::Find(V1);
    ASSERT_TRUE(Edit1) << "64-bit elst";
    EXPECT_EQ(Edit1->MediaTime, 2112u);
}

TEST(Mp4EditList, ThePrimingRoundTripsThroughMediaFoundationTimeToTheExactFrameCount) {
    // The decoder turns the priming into 100 ns units and back into frames. Truncating both
    // ways kept one priming sample (1600 of 44100 came back as 1599).
    for (const std::uint32_t Rate : {44100u, 48000u, 22050u}) {
        for (std::uint64_t Priming = 1; Priming <= 4096; ++Priming) {
            const Mp4EditList Edit{.MediaTime = Priming, .Timescale = Rate};
            ASSERT_EQ(Mp4EditList::FramesIn100ns(Edit.Priming100ns(), Rate), Priming) << Priming << " at " << Rate;
        }
    }
    EXPECT_EQ(Mp4EditList::FramesIn100ns(0, 44100), 0u);
    EXPECT_EQ(Mp4EditList::FramesIn100ns(-5, 44100), 0u);
    EXPECT_EQ(Mp4EditList::FramesIn100ns(10'000'000, 0), 0u);
    EXPECT_EQ((Mp4EditList{.MediaTime = 1600, .Timescale = 0}).Priming100ns(), 0);
}

TEST(Mp4EditList, LeavesFilesWithoutAUsableEditListAlone) {
    BytesSource NoEdts(MakeFile("soun", 1600, false, /*bWithEdts*/ false));
    EXPECT_FALSE(Mp4EditList::Find(NoEdts));
    BytesSource Zero(MakeFile("soun", 0));
    EXPECT_FALSE(Mp4EditList::Find(Zero)) << "media_time 0 needs nothing";
    BytesSource Empty(MakeFile("soun", 0xFFFFFFFFu));
    EXPECT_FALSE(Mp4EditList::Find(Empty)) << "an empty edit (-1) is not priming";
    BytesSource Video(MakeFile("vide", 1600));
    EXPECT_FALSE(Mp4EditList::Find(Video)) << "audio tracks only";
    BytesSource Huge(MakeFile("soun", 44100 * 60));
    EXPECT_FALSE(Mp4EditList::Find(Huge)) << "a minute of 'priming' is not an encoder delay";
}

TEST(Mp4EditList, SurvivesHostileHeaders) {
    std::vector<std::uint8_t> File = MakeFile("soun", 1600);
    // Truncate anywhere: never a crash, never a bogus answer past the data.
    for (std::size_t Cut = 0; Cut < File.size(); Cut += 7) {
        BytesSource Truncated(std::vector<std::uint8_t>(File.begin(), File.begin() + static_cast<std::ptrdiff_t>(Cut)));
        const std::optional<Mp4EditList> Edit = Mp4EditList::Find(Truncated);
        if (Edit) {
            EXPECT_LT(Edit->EdtsTypeOffset + 4, Cut + 1);
        }
    }
    // A moov claiming to be larger than the cap is not read.
    std::vector<std::uint8_t> Big = MakeBox("ftyp", {0, 0, 0, 0});
    Put32(Big, 0x7FFFFFFF);
    Big.insert(Big.end(), {'m', 'o', 'o', 'v'});
    BytesSource BigSource(Big);
    EXPECT_FALSE(Mp4EditList::Find(BigSource));
    // A box claiming size 3 (smaller than its header) stops the scan.
    std::vector<std::uint8_t> Tiny = {0, 0, 0, 3, 'm', 'o', 'o', 'v'};
    BytesSource TinySource(Tiny);
    EXPECT_FALSE(Mp4EditList::Find(TinySource));
}

// ADR-0238: the mdhd version byte was read before the bounds check, so an empty mdhd that ends
// the moov read one byte past the buffer (caught by the debug STL's bounds check; silent in Release).
TEST(Mp4EditList, AnEmptyMdhdAtTheEndOfTheMoovIsNotReadPastTheBuffer) {
    std::vector<std::uint8_t> Elst = {0, 0, 0, 0};
    Put32(Elst, 1);
    Put32(Elst, 7285091);
    Put32(Elst, 1600);
    Put32(Elst, 0x00010000);
    std::vector<std::uint8_t> Hdlr = {0, 0, 0, 0, 0, 0, 0, 0, 's', 'o', 'u', 'n'};
    Hdlr.resize(Hdlr.size() + 12, 0);
    const auto Mdia = MakeBox("mdia", Join({MakeBox("hdlr", Hdlr), MakeBox("mdhd", {})}));
    const auto Moov = MakeBox("moov", MakeBox("trak", Join({MakeBox("edts", MakeBox("elst", Elst)), Mdia})));
    BytesSource Source(Join({MakeBox("ftyp", {'d', 'a', 's', 'h', 0, 0, 0, 0}), Moov}));
    std::optional<Mp4EditList> Edit;
    ASSERT_NO_THROW(Edit = Mp4EditList::Find(Source));
    EXPECT_FALSE(Edit);
}

TEST(Mp4EditList, MaskShowsEdtsAsFreeAcrossShortReads) {
    const std::vector<std::uint8_t> File = MakeFile("soun", 1600);
    auto Inner = std::make_shared<BytesSource>(File, /*MaxRead*/ 3);
    BytesSource Probe(File);
    const std::optional<Mp4EditList> Edit = Mp4EditList::Find(Probe);
    ASSERT_TRUE(Edit);
    EditListMaskSource Masked(Inner, Edit->EdtsTypeOffset);
    std::vector<std::uint8_t> Seen;
    for (std::uint64_t Offset = 0; Offset < File.size();) {
        std::byte Buffer[3];
        const Result<std::size_t> Got = Masked.ReadAt(Offset, Buffer);
        ASSERT_TRUE(Got);
        for (std::size_t I = 0; I < *Got; ++I) {
            Seen.push_back(static_cast<std::uint8_t>(Buffer[I]));
        }
        Offset += *Got;
    }
    ASSERT_EQ(Seen.size(), File.size());
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(&Seen[Edit->EdtsTypeOffset]), 4), "free");
    Seen[Edit->EdtsTypeOffset] = 'e';
    Seen[Edit->EdtsTypeOffset + 1] = 'd';
    Seen[Edit->EdtsTypeOffset + 2] = 't';
    Seen[Edit->EdtsTypeOffset + 3] = 's';
    EXPECT_EQ(Seen, File) << "every other byte passes through";
    EXPECT_EQ(Masked.Size(), Inner->Size());
}
