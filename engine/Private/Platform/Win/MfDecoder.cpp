#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/Mp4EditList.h"
#include "engine/Public/Audio/Mp4Validator.h"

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
#include <vector>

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

    /** An HRESULT as hex for messages. */
    std::string HrText(const HRESULT Hr) {
        return std::format("0x{:08x}", static_cast<unsigned>(Hr));
    }

    /** CLSID of the in-box "MPEG4 Byte Stream Handler" (mfmp4srcsnk.dll); not in the SDK headers. */
    constexpr GUID ClsidMpeg4ByteStreamHandler = {0x271c3902, 0x6095, 0x4c45, {0xa2, 0x2f, 0x20, 0x09, 0x18, 0x16, 0xee, 0x9e}};

    /** A class factory taken straight from a System32 DLL, and the module it lives in. */
    struct InboxClass {
        /** The DLL (loaded once, never freed). */
        HMODULE Module = nullptr;
        /** Its factory for the requested CLSID. */
        ComPtr<IClassFactory> Factory;
    };

    /**
     * Loads Dll from System32 only and asks it directly for Clsid's factory. Bypasses the COM
     * registry and Media Foundation's handler/MFT registrations, so neither a third-party codec
     * pack nor a per-user CLSID override can put a different parser in front of our bytes (M6-23).
     */
    Result<InboxClass> LoadInboxClass(const wchar_t* Dll, const GUID& Clsid) {
        InboxClass Out;
        Out.Module = LoadLibraryExW(Dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!Out.Module) {
            return MakeError(ErrorCode::DecodeError, std::format("in-box Media Foundation component missing ({})", GetLastError()));
        }
        using GetClassObjectFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
        const auto GetClassObject = reinterpret_cast<GetClassObjectFn>(reinterpret_cast<void*>(GetProcAddress(Out.Module, "DllGetClassObject")));
        if (!GetClassObject) {
            return MakeError(ErrorCode::DecodeError, "in-box Media Foundation component has no class factory");
        }
        if (const HRESULT Hr = GetClassObject(Clsid, IID_PPV_ARGS(&Out.Factory)); FAILED(Hr)) {
            return MakeError(ErrorCode::DecodeError, "in-box Media Foundation class unavailable " + HrText(Hr));
        }
        return Out;
    }

    /** The in-box MPEG-4 source's factory (System32\mfmp4srcsnk.dll), loaded once. */
    const Result<InboxClass>& Mpeg4SourceClass() {
        static const Result<InboxClass> Class = LoadInboxClass(L"mfmp4srcsnk.dll", ClsidMpeg4ByteStreamHandler);
        return Class;
    }

    /**
     * The in-box AAC decoder (System32\MSAudDecMFT.dll), registered once as a process-local MFT.
     * The source reader enumerates local MFTs first, so it picks this one; the decoder it
     * actually built is then checked against this module (ObjectIsFromModule).
     */
    const Result<InboxClass>& AacDecoderClass() {
        static const Result<InboxClass> Class = []() -> Result<InboxClass> {
            Result<InboxClass> Loaded = LoadInboxClass(L"MSAudDecMFT.dll", CLSID_MSAACDecMFT);
            if (!Loaded) {
                return Loaded;
            }
            MFT_REGISTER_TYPE_INFO Input{MFMediaType_Audio, MFAudioFormat_AAC};
            MFT_REGISTER_TYPE_INFO Outputs[] = {{MFMediaType_Audio, MFAudioFormat_Float}, {MFMediaType_Audio, MFAudioFormat_PCM}};
            if (const HRESULT Hr = MFTRegisterLocal(Loaded->Factory.Get(), MFT_CATEGORY_AUDIO_DECODER, L"In-box AAC decoder (Unrecorded)", MFT_ENUM_FLAG_SYNCMFT, 1,
                                                    &Input, 2, Outputs);
                FAILED(Hr)) {
                return MakeError(ErrorCode::DecodeError, "cannot register the in-box AAC decoder " + HrText(Hr));
            }
            return Loaded;
        }();
        return Class;
    }

    /** True if the COM object's vtable lives in Module, i.e. the object comes from that DLL. */
    bool ObjectIsFromModule(IUnknown* Object, const HMODULE Module) {
        if (!Object || !Module) {
            return false;
        }
        const void* Vtable = *reinterpret_cast<void* const*>(Object);
        HMODULE Owner = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(Vtable), &Owner)) {
            return false;
        }
        return Owner == Module;
    }

    /** Completion callback that turns IMFByteStreamHandler's asynchronous creation into a blocking call. */
    class CreateObjectWaiter final : public IMFAsyncCallback {
    public:
        /** @param InHandler The handler whose EndCreateObject completes the call. */
        explicit CreateObjectWaiter(ComPtr<IMFByteStreamHandler> InHandler)
            : Handler(std::move(InHandler)), Done(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

        // --- IUnknown ---
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID Riid, void** Object) override {
            if (!Object) { return E_POINTER; }
            if (Riid == __uuidof(IUnknown) || Riid == __uuidof(IMFAsyncCallback)) {
                *Object = static_cast<IMFAsyncCallback*>(this);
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

        // --- IMFAsyncCallback ---
        HRESULT STDMETHODCALLTYPE GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* AsyncResult) override {
            MF_OBJECT_TYPE Type = MF_OBJECT_INVALID;
            ComPtr<IUnknown> Created;
            Status = Handler->EndCreateObject(AsyncResult, &Type, &Created);
            if (SUCCEEDED(Status) && Type == MF_OBJECT_MEDIASOURCE) {
                Created.As(&Source);
            }
            SetEvent(Done);
            return S_OK;
        }

        /** Waits for Invoke; false on timeout. */
        bool Wait(const DWORD Milliseconds) const { return Done && WaitForSingleObject(Done, Milliseconds) == WAIT_OBJECT_0; }

        /** EndCreateObject's result (valid after Wait). */
        HRESULT Status = E_PENDING;
        /** The media source (valid after Wait, if Status succeeded). */
        ComPtr<IMFMediaSource> Source;

    private:
        /** Closes the event. */
        ~CreateObjectWaiter() {
            if (Done) { CloseHandle(Done); }
        }

        /** The handler. */
        ComPtr<IMFByteStreamHandler> Handler;
        /** Signalled by Invoke. */
        HANDLE Done = nullptr;
        /** COM reference count. */
        std::atomic<ULONG> RefCount{1};
    };

    /**
     * Creates the MPEG-4 media source from the in-box handler only. The source resolver would
     * consult every registered byte-stream handler (third-party ones included) and could fall
     * back to sniffing other parsers; this goes to mfmp4srcsnk.dll directly.
     */
    Result<ComPtr<IMFMediaSource>> CreateMpeg4Source(IMFByteStream* ByteStream) {
        const Result<InboxClass>& Class = Mpeg4SourceClass();
        if (!Class) {
            return std::unexpected(Class.error());
        }
        ComPtr<IMFByteStreamHandler> Handler;
        if (const HRESULT Hr = Class->Factory->CreateInstance(nullptr, IID_PPV_ARGS(&Handler)); FAILED(Hr)) {
            return MakeError(ErrorCode::DecodeError, "cannot create the MPEG-4 source " + HrText(Hr));
        }
        ComPtr<CreateObjectWaiter> Waiter;
        Waiter.Attach(new CreateObjectWaiter(Handler));
        ComPtr<IUnknown> Cancel;
        if (const HRESULT Hr = Handler->BeginCreateObject(ByteStream, L"stream.m4a", MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_READ, nullptr, &Cancel, Waiter.Get(), nullptr);
            FAILED(Hr)) {
            return MakeError(ErrorCode::DecodeError, "not a decodable MP4/AAC stream " + HrText(Hr));
        }
        // The parser reads the header through our byte source (the network, for a fresh stream).
        constexpr DWORD OpenTimeoutMs = 60'000;
        if (!Waiter->Wait(OpenTimeoutMs)) {
            if (Cancel) {
                Handler->CancelObjectCreation(Cancel.Get());
            }
            return MakeError(ErrorCode::Timeout, "MPEG-4 source creation timed out");
        }
        if (FAILED(Waiter->Status) || !Waiter->Source) {
            return MakeError(ErrorCode::DecodeError, "not a decodable MP4/AAC stream " + HrText(Waiter->Status));
        }
        return Waiter->Source;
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
                        const auto SkipFrames = static_cast<std::size_t>(Mp4EditList::FramesIn100ns(Behind, Format.SampleRate));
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

    // M6-23: our own bounds-checked validation runs before Media Foundation sees a byte. Only a
    // single-track AAC-LC / HE-AAC MP4 with consistent box sizes and sample tables gets through;
    // fragments are checked when first read. Anything else is a clean DecodeError.
    Result<std::shared_ptr<Mp4ValidatingSource>> Gate = Mp4ValidatingSource::Open(std::move(Source));
    if (!Gate) {
        return std::unexpected(Gate.error());
    }

    // Media Foundation returns no samples for fragmented MP4 with an edit list (YouTube Music
    // art tracks): hide it from the parser and drop the priming ourselves (Mp4EditList). The
    // metadata boxes the gate bounded but did not parse are hidden the same way.
    std::vector<std::uint64_t> Hidden = (*Gate)->GetHiddenTypeOffsets();
    const std::optional<Mp4EditList> Edit = Mp4EditList::Find(**Gate);
    if (Edit) {
        Hidden.push_back(Edit->EdtsTypeOffset);
    }
    std::shared_ptr<IByteSource> ParserSource = *Gate;
    if (!Hidden.empty()) {
        ParserSource = std::make_shared<EditListMaskSource>(ParserSource, std::move(Hidden));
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

    // The in-box MPEG-4 source, created directly (no resolver, no sniffing, no third-party handler).
    Result<ComPtr<IMFMediaSource>> MediaSource = CreateMpeg4Source(ByteStream.Get());
    if (!MediaSource) {
        return std::unexpected(MediaSource.error());
    }
    // Media Foundation must see exactly the one stream the gate admitted.
    {
        ComPtr<IMFPresentationDescriptor> Presentation;
        DWORD Streams = 0;
        if (FAILED((*MediaSource)->CreatePresentationDescriptor(&Presentation)) || FAILED(Presentation->GetStreamDescriptorCount(&Streams)) || Streams != 1) {
            (*MediaSource)->Shutdown();
            return MakeError(ErrorCode::DecodeError, "MPEG-4 source does not expose exactly one stream");
        }
    }
    const Result<InboxClass>& AacDecoder = AacDecoderClass();
    if (!AacDecoder) {
        (*MediaSource)->Shutdown();
        return std::unexpected(AacDecoder.error());
    }

    // No converter MFTs (the AAC decoder produces float PCM itself). DISABLE_DXVA is belt and
    // braces only: it applies to video decoding with a D3D manager, which this audio-only reader
    // never has. The source reader owns and shuts down the source.
    ComPtr<IMFAttributes> ReaderAttributes;
    MFCreateAttributes(&ReaderAttributes, 2);
    ReaderAttributes->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, TRUE);
    ReaderAttributes->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    ComPtr<IMFSourceReader> Reader;
    if (const HRESULT Hr = MFCreateSourceReaderFromMediaSource(MediaSource->Get(), ReaderAttributes.Get(), &Reader); FAILED(Hr)) {
        (*MediaSource)->Shutdown();
        return MakeError(ErrorCode::DecodeError, "not a decodable MP4/AAC stream " + HrText(Hr));
    }
    Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);

    // The parser's view must agree with the gate's: raw AAC, mono or stereo.
    {
        ComPtr<IMFMediaType> Native;
        GUID Subtype = GUID_NULL;
        if (FAILED(Reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &Native)) ||
            FAILED(Native->GetGUID(MF_MT_SUBTYPE, &Subtype)) || Subtype != MFAudioFormat_AAC || MFGetAttributeUINT32(Native.Get(), MF_MT_AAC_PAYLOAD_TYPE, 0) != 0 ||
            MFGetAttributeUINT32(Native.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) > 2) {
            YTM_LOG(LogAudio, Warning, "Media Foundation's view of the stream is not raw AAC; refusing it");
            return MakeError(ErrorCode::DecodeError, "the stream is not raw AAC");
        }
    }

    ComPtr<IMFMediaType> Wanted;
    MFCreateMediaType(&Wanted);
    Wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    Wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    if (const HRESULT Hr = Reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, Wanted.Get()); FAILED(Hr)) {
        return MakeError(ErrorCode::DecodeError, "cannot decode to float PCM " + HrText(Hr));
    }
    // The decoder the reader built must be the in-box one we registered.
    {
        ComPtr<IMFSourceReaderEx> ReaderEx;
        GUID Category = GUID_NULL;
        ComPtr<IMFTransform> Transform;
        if (FAILED(Reader.As(&ReaderEx)) ||
            FAILED(ReaderEx->GetTransformForStream(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &Category, &Transform)) ||
            !ObjectIsFromModule(Transform.Get(), AacDecoder->Module)) {
            YTM_LOG(LogAudio, Warning, "The AAC decoder Media Foundation chose is not the in-box one; refusing it");
            return MakeError(ErrorCode::DecodeError, "unexpected AAC decoder");
        }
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

    const LONGLONG Priming100ns = Edit ? static_cast<LONGLONG>(Edit->Priming100ns()) : 0;
    return std::unique_ptr<IAudioDecoder>(std::make_unique<MfDecoder>(std::move(Reader), std::move(ParserSource), Format, Duration, Priming100ns));
}

} // namespace unsignedhx
