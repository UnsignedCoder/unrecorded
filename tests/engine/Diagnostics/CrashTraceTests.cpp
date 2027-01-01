// CrashTrace (ROADMAP 14.2.5, ADR-0322): the Android exit traces read at the next start. The
// tombstones here are built with a tiny protobuf writer using AOSP's tombstone.proto field
// numbers; the emulator check (TESTING.md "Crash handling on the emulator") reads real ones.

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "engine/Public/Diagnostics/CrashTrace.h"

using namespace unsignedhx;

namespace {
    /** A minimal protobuf writer for the test tombstones. */
    struct Proto {
        std::vector<std::uint8_t> Data;

        void Varint(std::uint64_t V) {
            while (V >= 0x80) {
                Data.push_back(static_cast<std::uint8_t>(V | 0x80));
                V >>= 7;
            }
            Data.push_back(static_cast<std::uint8_t>(V));
        }
        Proto& Int(std::uint32_t Field, std::uint64_t V) {
            Varint(static_cast<std::uint64_t>(Field) << 3);
            Varint(V);
            return *this;
        }
        Proto& Bytes(std::uint32_t Field, const std::vector<std::uint8_t>& B) {
            Varint((static_cast<std::uint64_t>(Field) << 3) | 2);
            Varint(B.size());
            Data.insert(Data.end(), B.begin(), B.end());
            return *this;
        }
        Proto& Str(std::uint32_t Field, const std::string& S) { return Bytes(Field, std::vector<std::uint8_t>(S.begin(), S.end())); }
        Proto& Msg(std::uint32_t Field, const Proto& M) { return Bytes(Field, M.Data); }
        Proto& Fixed64(std::uint32_t Field) {
            Varint((static_cast<std::uint64_t>(Field) << 3) | 1);
            for (int I = 0; I < 8; ++I) Data.push_back(0xAB);
            return *this;
        }
    };

    Proto Frame(std::uint64_t RelPc, const std::string& Function, std::uint64_t Offset, const std::string& File, const std::string& BuildId) {
        Proto F;
        F.Int(1, RelPc).Int(2, RelPc + 0x7000000000).Int(3, 0x7ffff000).Str(4, Function).Int(5, Offset).Str(6, File).Int(7, 0).Str(8, BuildId);
        return F;
    }

    /** A native crash in thread 4242 ("ytm-decode") of pid 4200, plus a second thread and the noise a real tombstone has. */
    std::vector<std::uint8_t> SampleTombstone() {
        Proto Signal;
        Signal.Int(1, 11).Str(2, "SIGSEGV").Int(3, 1).Str(4, "SEGV_MAPERR").Int(8, 1).Int(9, 0);
        Proto Crashing;
        Crashing.Int(1, 4242).Str(2, "ytm-decode");
        Proto Register;
        Register.Str(1, "x0").Int(2, 0xdeadbeef);
        Crashing.Msg(3, Register); // registers: never reported
        Crashing.Msg(4, Frame(0x1a2b4, "unsignedhx::AndroidAacDecoder::Decode()", 20,
                              "/data/app/~~Zx==/com.unsignedhub.unrecorded-Ab==/base.apk!libytm_engine.so", "0123456789abcdef"));
        Crashing.Msg(4, Frame(0x5560, "", 0, "/apex/com.android.runtime/lib64/bionic/libc.so", "fedcba"));
        Proto Other;
        Other.Int(1, 4200).Str(2, "main").Msg(4, Frame(0x10, "OtherThreadSecret", 0, "/system/lib64/libother.so", ""));
        Proto CrashingEntry;
        CrashingEntry.Int(1, 4242).Msg(2, Crashing);
        Proto OtherEntry;
        OtherEntry.Int(1, 4200).Msg(2, Other);
        Proto Cause;
        Cause.Str(1, "null pointer dereference");
        Proto LogBuffer;
        LogBuffer.Str(1, "main").Str(2, "Cookie: SAPISID=log-secret");

        Proto T;
        T.Int(1, 3).Str(2, "google/sdk_gphone64_x86_64/emu64x:17/fingerprint").Str(4, "2026-12-31 10:00:00")
            .Int(5, 4200).Int(6, 4242).Int(7, 10123).Str(8, "u:r:untrusted_app:s0")
            .Str(9, "com.unsignedhub.unrecorded").Msg(10, Signal)
            .Str(14, "decoder failed for https://rr1.googlevideo.com/videoplayback?sig=SECRETSIG&expire=1 Cookie: SID=abort-secret")
            .Msg(15, Cause).Msg(16, OtherEntry).Msg(16, CrashingEntry).Msg(18, LogBuffer).Fixed64(99);
        return T.Data;
    }
} // namespace

TEST(CrashTrace, ReadsTheCrashingThreadOfATombstone) {
    const std::vector<std::uint8_t> Bytes = SampleTombstone();
    Result<CrashTrace::Tombstone> Crash = CrashTrace::ParseTombstone(Bytes);
    ASSERT_TRUE(Crash) << Crash.error().ToString();
    EXPECT_EQ(Crash->Pid, 4200);
    EXPECT_EQ(Crash->Tid, 4242);
    EXPECT_EQ(Crash->SignalNumber, 11);
    EXPECT_EQ(Crash->SignalName, "SIGSEGV");
    EXPECT_EQ(Crash->SignalCodeName, "SEGV_MAPERR");
    EXPECT_TRUE(Crash->bHasFaultAddress);
    EXPECT_EQ(Crash->ThreadName, "ytm-decode");
    ASSERT_EQ(Crash->Frames.size(), 2u);
    EXPECT_EQ(Crash->Frames[0].RelPc, 0x1a2b4u);
    EXPECT_EQ(Crash->Frames[0].FileName, "libytm_engine.so"); // no folder, no APK prefix
    EXPECT_EQ(Crash->Frames[0].BuildId, "0123456789abcdef");
    EXPECT_EQ(Crash->Frames[1].FileName, "libc.so");
    ASSERT_EQ(Crash->Causes.size(), 1u);

    const std::string Text = CrashTrace::Format(*Crash);
    EXPECT_NE(Text.find("Signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0000000000000000"), std::string::npos) << Text;
    EXPECT_NE(Text.find("#00 pc 000000000001a2b4  libytm_engine.so (unsignedhx::AndroidAacDecoder::Decode()+20) (BuildId: 0123456789abcdef)"),
              std::string::npos) << Text;
    EXPECT_NE(Text.find("#01 pc 0000000000005560  libc.so (BuildId: fedcba)"), std::string::npos) << Text;
    EXPECT_NE(Text.find("Cause: null pointer dereference"), std::string::npos);
    // Nothing but the crashing thread's frames and the signal: no registers, logs, other threads, paths or secrets.
    for (const char* Gone : {"OtherThreadSecret", "deadbeef", "log-secret", "abort-secret", "SECRETSIG", "/data/app", "fingerprint", "untrusted_app"}) {
        EXPECT_EQ(Text.find(Gone), std::string::npos) << Gone << " in:\n" << Text;
    }
    EXPECT_NE(Text.find("Abort message: 'decoder failed"), std::string::npos) << Text;
    EXPECT_EQ(CrashTrace::Summarise(2, Bytes), Text);
}

TEST(CrashTrace, RefusesWhatIsNotATombstone) {
    EXPECT_FALSE(CrashTrace::ParseTombstone({}));
    const std::string NotProto = "*** *** *** *** *** *** *** text tombstone";
    EXPECT_FALSE(CrashTrace::ParseTombstone(std::span(reinterpret_cast<const std::uint8_t*>(NotProto.data()), NotProto.size())));
    Proto NoSignal;
    NoSignal.Int(5, 1).Int(6, 2);
    EXPECT_FALSE(CrashTrace::ParseTombstone(NoSignal.Data));
    // A length running past the end, a group wire type, a 11-byte varint.
    EXPECT_FALSE(CrashTrace::ParseTombstone(std::vector<std::uint8_t>{0x52, 0x10, 0x08}));
    EXPECT_FALSE(CrashTrace::ParseTombstone(std::vector<std::uint8_t>{0x53, 0x00}));
    EXPECT_FALSE(CrashTrace::ParseTombstone(std::vector<std::uint8_t>(11, 0xFF)));
    EXPECT_NE(CrashTrace::Summarise(2, std::vector<std::uint8_t>{0x52, 0x10}).find("couldn't be read"), std::string::npos);
    EXPECT_NE(CrashTrace::Summarise(2, {}).find("No trace"), std::string::npos);
}

TEST(CrashTrace, MutatedTombstonesNeverCrash) {
    const std::vector<std::uint8_t> Base = SampleTombstone();
    std::mt19937 Rng(0x1425u);
    int Parsed = 0;
    for (int Round = 0; Round < 5000; ++Round) {
        std::vector<std::uint8_t> Data = Base;
        for (int Step = 0, Steps = 1 + static_cast<int>(Rng() % 6); Step < Steps; ++Step) {
            const std::size_t At = Rng() % Data.size();
            switch (Rng() % 3) {
                case 0: Data[At] = static_cast<std::uint8_t>(Rng()); break;
                case 1: Data.erase(Data.begin() + static_cast<std::ptrdiff_t>(At)); break;
                default: Data.insert(Data.begin() + static_cast<std::ptrdiff_t>(At), static_cast<std::uint8_t>(Rng())); break;
            }
            if (Data.empty()) Data.push_back(0);
        }
        Result<CrashTrace::Tombstone> Crash = CrashTrace::ParseTombstone(Data);
        if (Crash) {
            ++Parsed;
            EXPECT_LE(Crash->Frames.size(), CrashTrace::MaxFrames);
            EXPECT_LE(Crash->AbortMessage.size(), CrashTrace::MaxAbortMessage + 3);
            (void)CrashTrace::Format(*Crash);
        }
    }
    EXPECT_GT(Parsed, 0); // some mutations keep a valid message
}

TEST(CrashTrace, AnrKeepsOnlyTheMainThread) {
    const std::string Trace =
        "\n----- pid 4200 at 2026-12-31 10:00:00 -----\nCmd line: com.unsignedhub.unrecorded\n\n"
        "\"Signal Catcher\" daemon prio=10 tid=2 Runnable\n  at /data/user/0/secret/path\n\n"
        "\"main\" prio=5 tid=1 Sleeping\n  | group=\"main\" sCount=1\n  at java.lang.Thread.sleep(Native method)\n"
        "  at com.unsignedhub.unrecorded.MainActivity.onCreate(MainActivity.kt:20)\x1b[31m\n\n"
        "\"ytm-net\" prio=5 tid=9 Native\n  at Cookie: SID=x\n";
    const std::string Main = CrashTrace::AnrMainThread(Trace);
    EXPECT_TRUE(Main.starts_with("\"main\" prio=5 tid=1 Sleeping\n")) << Main;
    EXPECT_NE(Main.find("MainActivity.kt:20"), std::string::npos);
    EXPECT_EQ(Main.find("Signal Catcher"), std::string::npos);
    EXPECT_EQ(Main.find("ytm-net"), std::string::npos);
    EXPECT_EQ(Main.find('\x1b'), std::string::npos) << "control characters are escaped";
    EXPECT_EQ(CrashTrace::AnrMainThread("no threads here"), "");
    const auto* Raw = reinterpret_cast<const std::uint8_t*>(Trace.data());
    EXPECT_TRUE(CrashTrace::Summarise(3, std::span(Raw, Trace.size())).starts_with("ANR, main thread:\n\"main\""));
}
