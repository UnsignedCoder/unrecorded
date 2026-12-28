#include "tools/drift-meter/Capture/ProcessLoopbackCapture.h"

#include <windows.h>

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>

using Microsoft::WRL::ComPtr;

namespace unsignedhx {
    namespace {
        /** Capture rate requested from the audio engine (it converts from the mix format). */
        constexpr std::uint32_t CaptureRate = 48000;
        /** Capture channel count. */
        constexpr std::uint16_t CaptureChannels = 2;
        /** Shared-mode buffer length requested, in 100-ns units (200 ms leaves room for a slow loop iteration). */
        constexpr REFERENCE_TIME BufferDuration = 2'000'000;
        /** Stamp disagreement (frames) tolerated before a packet is re-placed on its QPC stamp: 2 ms. */
        constexpr std::int64_t PlacementToleranceFrames = CaptureRate / 500;
        /** How long to wait for ActivateAudioInterfaceAsync to complete. */
        constexpr DWORD ActivationTimeoutMs = 5000;

        /** @brief QueryPerformanceCounter in 100-ns units, the unit GetBuffer reports its QPC position in. */
        std::int64_t QpcNow100ns() {
            LARGE_INTEGER Frequency{};
            LARGE_INTEGER Counter{};
            QueryPerformanceFrequency(&Frequency);
            QueryPerformanceCounter(&Counter);
            // Split to avoid overflowing Counter x 10^7 on a machine with a long uptime.
            const std::int64_t Whole = Counter.QuadPart / Frequency.QuadPart;
            const std::int64_t Remainder = Counter.QuadPart % Frequency.QuadPart;
            return Whole * 10'000'000 + Remainder * 10'000'000 / Frequency.QuadPart;
        }

        /** @brief "0x88890004" for an HRESULT (look it up in audioclient.h / winerror.h). */
        std::string DescribeHresult(const HRESULT Hr) {
            return std::format("{:#010x}", static_cast<std::uint32_t>(Hr));
        }

        /**
         * @brief Agile completion handler for ActivateAudioInterfaceAsync.
         *
         * The activation completes on an MTA worker thread; FtmBase makes the object agile, as
         * the API requires. The handler only stores the result and signals an event that the
         * capture thread waits on.
         */
        class ActivationHandler final
            : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase,
                                                  IActivateAudioInterfaceCompletionHandler> {
        public:
            /** @brief Creates the completion event. */
            ActivationHandler() : CompletedEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

            /** @brief Closes the completion event. */
            ~ActivationHandler() override {
                if (CompletedEvent) {
                    CloseHandle(CompletedEvent);
                }
            }

            ActivationHandler(const ActivationHandler&) = delete;
            ActivationHandler& operator=(const ActivationHandler&) = delete;

            /** @brief Called by the audio stack when activation finishes; stores the client. */
            STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* Operation) override {
                HRESULT ActivateHr = E_FAIL;
                ComPtr<IUnknown> Unknown;
                const HRESULT Hr = Operation->GetActivateResult(&ActivateHr, &Unknown);
                if (FAILED(Hr)) {
                    ResultHr = Hr;
                } else if (FAILED(ActivateHr)) {
                    ResultHr = ActivateHr;
                } else {
                    ResultHr = Unknown.As(&Client);
                }
                SetEvent(CompletedEvent);
                return S_OK;
            }

            /** Signalled once ActivateCompleted has run. */
            HANDLE CompletedEvent = nullptr;
            /** Outcome of the activation. */
            HRESULT ResultHr = E_PENDING;
            /** The activated client (valid when ResultHr succeeded). */
            ComPtr<IAudioClient> Client;
        };

        /**
         * @brief One process-loopback stream and the timeline its packets are placed on.
         *
         * Owned and touched only by the capture thread.
         */
        struct LoopbackStream {
            /** Activated client. */
            ComPtr<IAudioClient> Client;
            /** Capture service of Client. */
            ComPtr<IAudioCaptureClient> Capture;
            /** Event the client signals when a packet is ready. */
            HANDLE ReadyEvent = nullptr;
            /** Output: audio, stats and description. */
            LoopbackCaptureResult Output;
            /** Timeline frame where the next contiguous packet would go. */
            std::int64_t NextFrame = 0;
            /** A packet has been placed (the first one always goes on its stamp). */
            bool bAnchored = false;

            LoopbackStream() = default;
            LoopbackStream(const LoopbackStream&) = delete;
            LoopbackStream& operator=(const LoopbackStream&) = delete;

            /** @brief Stops the client and closes the event. */
            ~LoopbackStream() {
                if (Client) {
                    Client->Stop();
                }
                if (ReadyEvent) {
                    CloseHandle(ReadyEvent);
                }
            }

            /**
             * @brief Activates and initialises process loopback for one PID.
             * @param Pid Target process.
             * @return Nothing, or DeviceError with the failing step and HRESULT.
             */
            Result<void> Open(const std::uint32_t Pid) {
                AUDIOCLIENT_ACTIVATION_PARAMS Params{};
                Params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
                Params.ProcessLoopbackParams.TargetProcessId = Pid;
                Params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
                PROPVARIANT Activation{};
                Activation.vt = VT_BLOB;
                Activation.blob.cbSize = sizeof(Params);
                Activation.blob.pBlobData = reinterpret_cast<BYTE*>(&Params);

                ComPtr<ActivationHandler> Handler = Microsoft::WRL::Make<ActivationHandler>();
                if (!Handler || !Handler->CompletedEvent) {
                    return MakeError(ErrorCode::DeviceError, "cannot create the activation handler");
                }
                ComPtr<IActivateAudioInterfaceAsyncOperation> Operation;
                HRESULT Hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &Activation, Handler.Get(), &Operation);
                if (FAILED(Hr)) {
                    return MakeError(ErrorCode::DeviceError,
                                     std::format("ActivateAudioInterfaceAsync failed {} (process loopback is documented from Windows build 20348; older builds may lack it)", DescribeHresult(Hr)));
                }
                if (WaitForSingleObject(Handler->CompletedEvent, ActivationTimeoutMs) != WAIT_OBJECT_0) {
                    return MakeError(ErrorCode::DeviceError, "process loopback activation timed out");
                }
                if (FAILED(Handler->ResultHr)) {
                    return MakeError(ErrorCode::DeviceError, std::format("process loopback activation for pid {} failed {}", Pid, DescribeHresult(Handler->ResultHr)));
                }
                Client = Handler->Client;

                WAVEFORMATEX Format{};
                Format.wFormatTag = WAVE_FORMAT_PCM;
                Format.nChannels = CaptureChannels;
                Format.nSamplesPerSec = CaptureRate;
                Format.wBitsPerSample = 16;
                Format.nBlockAlign = static_cast<WORD>(CaptureChannels * Format.wBitsPerSample / 8);
                Format.nAvgBytesPerSec = CaptureRate * Format.nBlockAlign;
                Hr = Client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                        BufferDuration, 0, &Format, nullptr);
                if (FAILED(Hr)) {
                    return MakeError(ErrorCode::DeviceError, std::format("IAudioClient::Initialize failed {}", DescribeHresult(Hr)));
                }
                Hr = Client->GetService(IID_PPV_ARGS(&Capture));
                if (FAILED(Hr)) {
                    return MakeError(ErrorCode::DeviceError, std::format("GetService(IAudioCaptureClient) failed {}", DescribeHresult(Hr)));
                }
                ReadyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (!ReadyEvent) {
                    return MakeError(ErrorCode::DeviceError, "CreateEvent failed");
                }
                Hr = Client->SetEventHandle(ReadyEvent);
                if (FAILED(Hr)) {
                    return MakeError(ErrorCode::DeviceError, std::format("SetEventHandle failed {}", DescribeHresult(Hr)));
                }
                Output.Audio.SampleRate = CaptureRate;
                Output.Audio.Channels = CaptureChannels;
                return {};
            }

            /**
             * @brief Drains every ready packet onto the timeline.
             * @param StartQpc Capture start instant (100-ns QPC units): timeline frame 0.
             * @return Nothing, or DeviceError when the client fails (e.g. the process exited).
             */
            Result<void> Drain(const std::int64_t StartQpc) {
                for (;;) {
                    UINT32 PacketFrames = 0;
                    HRESULT Hr = Capture->GetNextPacketSize(&PacketFrames);
                    if (FAILED(Hr)) {
                        return MakeError(ErrorCode::DeviceError, std::format("GetNextPacketSize failed {}", DescribeHresult(Hr)));
                    }
                    if (PacketFrames == 0) {
                        return {};
                    }

                    BYTE* Data = nullptr;
                    UINT32 Frames = 0;
                    DWORD Flags = 0;
                    UINT64 DevicePosition = 0;
                    UINT64 QpcPosition = 0;
                    Hr = Capture->GetBuffer(&Data, &Frames, &Flags, &DevicePosition, &QpcPosition);
                    if (FAILED(Hr)) {
                        return MakeError(ErrorCode::DeviceError, std::format("GetBuffer failed {}", DescribeHresult(Hr)));
                    }
                    Place(Data, Frames, Flags, QpcPosition, StartQpc);
                    Capture->ReleaseBuffer(Frames);
                }
            }

            /** @brief Puts one packet on the timeline (see the class doc for the rules). */
            void Place(const BYTE* Data, const UINT32 Frames, const DWORD Flags, const UINT64 QpcPosition, const std::int64_t StartQpc) {
                LoopbackCaptureStats& Stats = Output.Stats;
                ++Stats.Packets;
                std::int64_t Stamp = static_cast<std::int64_t>(QpcPosition);
                if ((Flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0 || QpcPosition == 0) {
                    // No usable stamp: the packet just arrived, so its first frame is roughly its length ago.
                    ++Stats.TimestampErrors;
                    Stamp = QpcNow100ns() - static_cast<std::int64_t>(Frames) * 10'000'000 / CaptureRate;
                }
                const bool bSilent = (Flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const bool bDiscontinuity = (Flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0;
                Stats.SilentPackets += bSilent ? 1 : 0;
                Stats.Discontinuities += bDiscontinuity ? 1 : 0;

                const double StampFrames = static_cast<double>(Stamp - StartQpc) * CaptureRate / 1e7;
                const auto StampFrame = static_cast<std::int64_t>(std::llround(StampFrames));
                std::int64_t Target = NextFrame;
                if (!bAnchored || bDiscontinuity) {
                    Target = StampFrame;
                } else if (std::llabs(StampFrame - NextFrame) > PlacementToleranceFrames) {
                    Target = StampFrame;
                    ++Stats.TimelineCorrections;
                }
                bAnchored = true;

                // Audio from before the start instant (the first packet can straddle it) is dropped.
                std::int64_t Skip = 0;
                if (Target < 0) {
                    Skip = std::min<std::int64_t>(-Target, Frames);
                    Target = 0;
                }
                const std::int64_t Kept = static_cast<std::int64_t>(Frames) - Skip;
                std::vector<float>& Samples = Output.Audio.Interleaved;
                const auto CurrentFrames = static_cast<std::int64_t>(Samples.size() / CaptureChannels);
                if (Target > CurrentFrames) {
                    Stats.GapFrames += static_cast<std::size_t>(Target - CurrentFrames);
                }
                // Resize to exactly Target first: a gap becomes zeros, an overlap overwrites the tail.
                Samples.resize(static_cast<std::size_t>(Target) * CaptureChannels, 0.0F);
                const auto* Pcm = reinterpret_cast<const std::int16_t*>(Data);
                for (std::int64_t F = Skip; F < static_cast<std::int64_t>(Frames); ++F) {
                    for (std::size_t C = 0; C < CaptureChannels; ++C) {
                        const float Value = bSilent || Data == nullptr ? 0.0F : static_cast<float>(Pcm[F * CaptureChannels + C]) / 32768.0F;
                        Samples.push_back(Value);
                    }
                }
                NextFrame = Target + Kept;
            }
        };
    } // namespace

    Result<std::string> ProcessLoopbackCapture::DescribeProcess(const std::uint32_t Pid) {
        HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
        if (!Process) {
            return MakeError(ErrorCode::NotFound, std::format("cannot open pid {} (error {})", Pid, GetLastError()));
        }
        DWORD ExitCode = 0;
        const bool bRunning = GetExitCodeProcess(Process, &ExitCode) && ExitCode == STILL_ACTIVE;
        std::array<wchar_t, MAX_PATH> Name{};
        DWORD Length = static_cast<DWORD>(Name.size());
        const bool bNamed = QueryFullProcessImageNameW(Process, 0, Name.data(), &Length) != 0;
        CloseHandle(Process);
        if (!bRunning) {
            return MakeError(ErrorCode::NotFound, std::format("pid {} has exited", Pid));
        }
        if (!bNamed) {
            return std::format("pid {}", Pid);
        }
        return std::format("pid {} ({})", Pid, std::filesystem::path(std::wstring(Name.data(), Length)).filename().string());
    }

    Result<std::pair<LoopbackCaptureResult, LoopbackCaptureResult>> ProcessLoopbackCapture::CaptureBoth(const DualCaptureOptions& Options) {
        if (!(Options.Seconds > 0.0 && Options.Seconds <= 3600.0)) {
            return MakeError(ErrorCode::InvalidArgument, "capture length must be between 0 and 3600 seconds");
        }
        Result<std::string> NameA = DescribeProcess(Options.PidA);
        if (!NameA) {
            return std::unexpected(NameA.error());
        }
        Result<std::string> NameB = DescribeProcess(Options.PidB);
        if (!NameB) {
            return std::unexpected(NameB.error());
        }

        LoopbackStream StreamA;
        LoopbackStream StreamB;
        if (Result<void> Opened = StreamA.Open(Options.PidA); !Opened) {
            return std::unexpected(Opened.error());
        }
        if (Result<void> Opened = StreamB.Open(Options.PidB); !Opened) {
            return std::unexpected(Opened.error());
        }
        StreamA.Output.Description = *NameA;
        StreamB.Output.Description = *NameB;
        const auto ReserveSamples = static_cast<std::size_t>(Options.Seconds * CaptureRate * CaptureChannels * 1.05);
        StreamA.Output.Audio.Interleaved.reserve(ReserveSamples);
        StreamB.Output.Audio.Interleaved.reserve(ReserveSamples);

        const std::int64_t StartQpc = QpcNow100ns();
        HRESULT Hr = StreamA.Client->Start();
        if (SUCCEEDED(Hr)) {
            Hr = StreamB.Client->Start();
        }
        if (FAILED(Hr)) {
            return MakeError(ErrorCode::DeviceError, std::format("IAudioClient::Start failed {}", DescribeHresult(Hr)));
        }

        const auto Duration100ns = static_cast<std::int64_t>(Options.Seconds * 1e7);
        const std::array<HANDLE, 2> Events{StreamA.ReadyEvent, StreamB.ReadyEvent};
        std::int64_t LastProgressSecond = -1;
        for (;;) {
            const std::int64_t Elapsed = QpcNow100ns() - StartQpc;
            if (Elapsed >= Duration100ns || (Options.StopRequested && Options.StopRequested->load())) {
                break;
            }
            if (Options.bShowProgress && Elapsed / 10'000'000 != LastProgressSecond) {
                LastProgressSecond = Elapsed / 10'000'000;
                std::fprintf(stderr, "\rcapturing %lld / %.0f s", static_cast<long long>(LastProgressSecond), Options.Seconds);
            }
            // Whichever stream signals, drain both: it keeps them equally fresh and costs nothing.
            WaitForMultipleObjects(static_cast<DWORD>(Events.size()), Events.data(), FALSE, 50);
            if (Result<void> Drained = StreamA.Drain(StartQpc); !Drained) {
                return std::unexpected(Drained.error());
            }
            if (Result<void> Drained = StreamB.Drain(StartQpc); !Drained) {
                return std::unexpected(Drained.error());
            }
        }
        if (Options.bShowProgress) {
            std::fprintf(stderr, "\n");
        }
        StreamA.Client->Stop();
        StreamB.Client->Stop();

        // Both timelines end at the stop instant: pad the one whose last packet came earlier.
        const auto EndFrame = static_cast<std::size_t>(static_cast<double>(QpcNow100ns() - StartQpc) * CaptureRate / 1e7);
        for (LoopbackStream* Stream : {&StreamA, &StreamB}) {
            std::vector<float>& Samples = Stream->Output.Audio.Interleaved;
            Samples.resize(std::min(Samples.size(), EndFrame * CaptureChannels));
            Samples.resize(EndFrame * CaptureChannels, 0.0F);
        }
        return std::pair{std::move(StreamA.Output), std::move(StreamB.Output)};
    }
} // namespace unsignedhx
