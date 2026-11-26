#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Mp4EditList.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

#include "engine/Public/Core/LogCategories.h"

using Microsoft::WRL::ComPtr;

namespace unsignedhx {

namespace {
    /** MFStartup once per process; MF stays up for the app's lifetime (shutdown at exit is not required). */
    HRESULT EnsureMediaFoundation() {
        static std::once_flag Once;
        static HRESULT Result = E_FAIL;
        std::call_once(Once, [] { Result = MFStartup(MF_VERSION, MFSTARTUP_LITE); });
        return Result;
    }

    std::string HrText(const HRESULT Hr) {
        return std::format("0x{:08x}", static_cast<unsigned>(Hr));
    }

    /**
     * Minimal read-only IStream over an IByteSource, so MFCreateMFByteStreamOnStream can
     * do the async plumbing Media Foundation needs.
     */
    class ByteSourceStream final : public IStream {
    public:
        explicit ByteSourceStream(std::shared_ptr<IByteSource> InSource) : Source(std::move(InSource)) {}

        // --- IUnknown ---
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Riid, void** Object) override {
            if (!Object) { return E_POINTER; }
            if (Riid == __uuidof(IUnknown) || Riid == __uuidof(ISequentialStream) || Riid == __uuidof(IStream)) {
                *Object = static_cast<IStream*>(this);
                AddRef();
                return S_OK;
            }
            *Object = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++RefCount; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG Count = --RefCount;
            if (Count == 0) { delete this; }
            return Count;
        }

        // --- ISequentialStream ---
        HRESULT STDMETHODCALLTYPE Read(void* Buffer, ULONG Bytes, ULONG* BytesRead) override {
            ULONG Total = 0;
            auto* Out = static_cast<std::byte*>(Buffer);
            while (Total < Bytes) {
                Result<std::size_t> Got = Source->ReadAt(Position, std::span<std::byte>(Out + Total, Bytes - Total));
                if (!Got) {
                    YTM_LOG(LogAudio, Warning, "Byte source read failed at {}: {}", Position, Got.error().ToString());
                    if (BytesRead) { *BytesRead = Total; }
                    return Total > 0 ? S_FALSE : E_FAIL;
                }
                if (*Got == 0) { break; }
                Total += static_cast<ULONG>(*Got);
                Position += *Got;
            }
            if (BytesRead) { *BytesRead = Total; }
            return Total == Bytes ? S_OK : S_FALSE;
        }
        HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

        // --- IStream ---
        HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER Move, DWORD Origin, ULARGE_INTEGER* NewPosition) override {
            std::int64_t Base = 0;
            switch (Origin) {
                case STREAM_SEEK_SET: Base = 0; break;
                case STREAM_SEEK_CUR: Base = static_cast<std::int64_t>(Position); break;
                case STREAM_SEEK_END: {
                    const auto Size = Source->Size();
                    if (!Size) { return STG_E_INVALIDFUNCTION; }
                    Base = static_cast<std::int64_t>(*Size);
                    break;
                }
                default: return STG_E_INVALIDFUNCTION;
            }
            const std::int64_t Target = Base + Move.QuadPart;
            if (Target < 0) { return STG_E_INVALIDFUNCTION; }
            Position = static_cast<std::uint64_t>(Target);
            if (NewPosition) { NewPosition->QuadPart = Position; }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Stat(STATSTG* Out, DWORD) override {
            if (!Out) { return STG_E_INVALIDPOINTER; }
            std::memset(Out, 0, sizeof(STATSTG));
            Out->type = STGTY_STREAM;
            Out->cbSize.QuadPart = Source->Size().value_or(0);
            Out->grfMode = STGM_READ;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

    private:
        ~ByteSourceStream() = default;

        std::shared_ptr<IByteSource> Source;
        std::uint64_t Position = 0;
        std::atomic<ULONG> RefCount{1};
    };

    /** IAudioDecoder over IMFSourceReader. */
    class MfDecoder final : public IAudioDecoder {
    public:
        MfDecoder(ComPtr<IMFSourceReader> InReader, std::shared_ptr<IByteSource> InSource, PcmFormat InFormat, std::chrono::milliseconds InDuration,
                  const LONGLONG InPriming100ns)
            : Reader(std::move(InReader)), Source(std::move(InSource)), Format(InFormat), Duration(InDuration), Priming100ns(InPriming100ns) {
            // Drop the encoder delay the hidden edit list described (Mp4EditList): a fresh
            // decoder behaves as if it had just seeked to the first real sample.
            PendingSeek100ns = Priming100ns > 0 ? Priming100ns : -1;
        }

        PcmFormat GetFormat() const override { return Format; }
        std::chrono::milliseconds GetDuration() const override { return Duration; }

        Result<std::size_t> DecodeNext(std::vector<float>& Out) override {
            while (true) {
                DWORD StreamIndex = 0;
                DWORD Flags = 0;
                LONGLONG Timestamp = 0;
                ComPtr<IMFSample> Sample;
                const HRESULT Hr = Reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &StreamIndex, &Flags, &Timestamp, &Sample);
                if (FAILED(Hr)) {
                    return MakeError(ErrorCode::DecodeError, "ReadSample failed " + HrText(Hr));
                }
                if (Flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                    return std::size_t{0};
                }
                if (!Sample) {
                    continue; // stream tick / gap, no data
                }
                ComPtr<IMFMediaBuffer> Buffer;
                if (FAILED(Sample->ConvertToContiguousBuffer(&Buffer))) {
                    return MakeError(ErrorCode::DecodeError, "ConvertToContiguousBuffer failed");
                }
                BYTE* Data = nullptr;
                DWORD Length = 0;
                if (FAILED(Buffer->Lock(&Data, nullptr, &Length))) {
                    return MakeError(ErrorCode::DecodeError, "buffer lock failed");
                }
                const auto* Samples = reinterpret_cast<const float*>(Data);
                std::size_t Count = Length / sizeof(float);
                std::size_t Skip = 0;

                // Sample-accurate seek: drop audio before the requested position.
                if (PendingSeek100ns >= 0) {
                    const LONGLONG Behind = PendingSeek100ns - Timestamp;
                    if (Behind > 0) {
                        const auto SkipFrames = static_cast<std::size_t>((Behind * static_cast<LONGLONG>(Format.SampleRate)) / 10'000'000);
                        Skip = std::min(Count, SkipFrames * Format.Channels);
                    }
                    if (Skip < Count) {
                        PendingSeek100ns = -1; // reached the target inside this chunk
                    }
                }
                Out.insert(Out.end(), Samples + Skip, Samples + Count);
                Buffer->Unlock();
                const std::size_t Frames = (Count - Skip) / Format.Channels;
                if (Frames == 0) {
                    // 0 means end of stream to every caller, so never return it for an empty
                    // chunk: an AAC priming packet decodes to nothing, and some tracks start with
                    // one (they used to "end" on the first read and get skipped, 2026-11-26).
                    // Also covers a chunk that lies wholly before a seek target.
                    continue;
                }
                return Frames;
            }
        }

        Result<std::chrono::milliseconds> Seek(const std::chrono::milliseconds Position) override {
            // AAC frames overlap (MDCT), so the first frame decoded after a seek is incomplete.
            // Seek PreRoll early and let DecodeNext discard up to the exact target, so the
            // first returned sample is fully reconstructed audio at Position.
            constexpr std::chrono::milliseconds PreRoll{200};
            const std::chrono::milliseconds SeekTo = Position > PreRoll ? Position - PreRoll : std::chrono::milliseconds{0};
            PROPVARIANT Var;
            // Media Foundation's timestamps are media time: presentation time + priming.
            InitPropVariantFromInt64(SeekTo.count() * 10'000 + Priming100ns, &Var);
            const HRESULT Hr = Reader->SetCurrentPosition(GUID_NULL, Var);
            PropVariantClear(&Var);
            if (FAILED(Hr)) {
                return MakeError(ErrorCode::DecodeError, "seek failed " + HrText(Hr));
            }
            PendingSeek100ns = Position.count() * 10'000 + Priming100ns;
            return Position;
        }

    private:
        ComPtr<IMFSourceReader> Reader;
        std::shared_ptr<IByteSource> Source;
        PcmFormat Format;
        std::chrono::milliseconds Duration;
        /** Encoder delay to drop (100ns units, media time), from the MP4 edit list; 0 if none. */
        LONGLONG Priming100ns = 0;
        /** Target of the last seek (100ns units, media time), or -1 when none is pending. */
        LONGLONG PendingSeek100ns = -1;
    };
} // namespace

Result<std::unique_ptr<IAudioDecoder>> CreateMediaFoundationDecoder(std::shared_ptr<IByteSource> Source) {
    // Media Foundation objects are free-threaded; ensure this thread has COM (MTA). If the thread
    // is already STA this returns RPC_E_CHANGED_MODE, which is fine for MF.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (const HRESULT Hr = EnsureMediaFoundation(); FAILED(Hr)) {
        return MakeError(ErrorCode::DecodeError, "MFStartup failed " + HrText(Hr));
    }

    // Media Foundation returns no samples for fragmented MP4 with an edit list (YouTube Music
    // art tracks): hide it from the parser and drop the priming ourselves (Mp4EditList).
    std::shared_ptr<IByteSource> ParserSource = Source;
    const std::optional<Mp4EditList> Edit = Mp4EditList::Find(*Source);
    if (Edit) {
        ParserSource = std::make_shared<EditListMaskSource>(Source, Edit->EdtsTypeOffset);
    }
    ComPtr<IStream> Stream;
    Stream.Attach(new ByteSourceStream(ParserSource));
    ComPtr<IMFByteStream> ByteStream;
    if (const HRESULT Hr = MFCreateMFByteStreamOnStream(Stream.Get(), &ByteStream); FAILED(Hr)) {
        return MakeError(ErrorCode::DecodeError, "MFCreateMFByteStreamOnStream failed " + HrText(Hr));
    }
    // Declare the container so MF uses its MP4 parser directly instead of sniffing content.
    if (ComPtr<IMFAttributes> StreamAttributes; SUCCEEDED(ByteStream.As(&StreamAttributes))) {
        StreamAttributes->SetString(MF_BYTESTREAM_CONTENT_TYPE, L"audio/mp4");
    }

    ComPtr<IMFSourceReader> Reader;
    if (const HRESULT Hr = MFCreateSourceReaderFromByteStream(ByteStream.Get(), nullptr, &Reader); FAILED(Hr)) {
        return MakeError(ErrorCode::DecodeError, "not a decodable MP4/AAC stream " + HrText(Hr));
    }
    Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);

    ComPtr<IMFMediaType> Wanted;
    MFCreateMediaType(&Wanted);
    Wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    Wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    if (const HRESULT Hr = Reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, Wanted.Get()); FAILED(Hr)) {
        return MakeError(ErrorCode::DecodeError, "cannot decode to float PCM " + HrText(Hr));
    }
    ComPtr<IMFMediaType> Actual;
    Reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &Actual);
    PcmFormat Format;
    Format.SampleRate = MFGetAttributeUINT32(Actual.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
    Format.Channels = MFGetAttributeUINT32(Actual.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
    if (Format.SampleRate == 0 || Format.Channels == 0 || Format.Channels > 8) {
        return MakeError(ErrorCode::DecodeError, "unsupported PCM output format");
    }

    std::chrono::milliseconds Duration{0};
    PROPVARIANT Var;
    PropVariantInit(&Var);
    if (SUCCEEDED(Reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &Var)) && Var.vt == VT_UI8) {
        Duration = std::chrono::milliseconds{static_cast<long long>(Var.uhVal.QuadPart / 10'000)};
    }
    PropVariantClear(&Var);

    const LONGLONG Priming100ns = Edit ? static_cast<LONGLONG>(Edit->MediaTime * 10'000'000ull / Edit->Timescale) : 0;
    return std::unique_ptr<IAudioDecoder>(std::make_unique<MfDecoder>(std::move(Reader), std::move(ParserSource), Format, Duration, Priming100ns));
}

} // namespace unsignedhx
