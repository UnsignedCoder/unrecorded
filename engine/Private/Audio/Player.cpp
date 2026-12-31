#include "engine/Public/Audio/Player.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "engine/Private/Audio/MiniaudioConfig.h"
#include "engine/Public/Audio/Crossfade.h"
#include "engine/Public/Audio/VariableRateResampler.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Resampler block size: callbacks larger than this are processed in several blocks. */
    constexpr std::size_t ResamplerBlockFrames = 2048;

    /**
     * Linear gain for a track's loudnessDb: loud tracks are attenuated fully, quiet ones boosted at
     * most +6 dB (the limiter in RenderAudio keeps a boosted peak under full scale, ADR-0235).
     * loudnessDb comes from YouTube's /player response: a non-finite value means no normalisation (R-07).
     */
    float LoudnessGain(const float LoudnessDb) {
        const float GainDb = std::isfinite(LoudnessDb) ? std::clamp(-LoudnessDb, -20.0f, 6.0f) : 0.0f;
        return std::pow(10.0f, GainDb / 20.0f);
    }

    struct DeviceBundle {
        ma_context Context{};
        ma_device Device{};
        bool bHasContext = false;
    };

    void DataCallback(ma_device* Device, void* Output, const void*, const ma_uint32 FrameCount) {
        static_cast<Player*>(Device->pUserData)->RenderAudio(static_cast<float*>(Output), FrameCount);
    }
} // namespace

namespace {
    std::string DeviceIdToHex(const ma_device_id& Id) {
        static constexpr char Digits[] = "0123456789abcdef";
        const auto* Bytes = reinterpret_cast<const unsigned char*>(&Id);
        std::string Hex;
        Hex.reserve(sizeof(Id) * 2);
        for (std::size_t I = 0; I < sizeof(Id); ++I) {
            Hex += Digits[Bytes[I] >> 4];
            Hex += Digits[Bytes[I] & 0x0F];
        }
        // Trim trailing zero bytes (ids are zero-padded strings).
        while (Hex.size() >= 2 && Hex.ends_with("00")) {
            Hex.resize(Hex.size() - 2);
        }
        return Hex;
    }

    /** Finds a device by hex id; fills Out and returns true if present. Unused on Android (no picker). */
    [[maybe_unused]] bool FindDeviceId(ma_context& Context, const std::string& Hex, ma_device_id& Out) {
        ma_device_info* Infos = nullptr;
        ma_uint32 Count = 0;
        if (ma_context_get_devices(&Context, &Infos, &Count, nullptr, nullptr) != MA_SUCCESS) {
            return false;
        }
        for (ma_uint32 I = 0; I < Count; ++I) {
            if (DeviceIdToHex(Infos[I].id) == Hex) {
                Out = Infos[I].id;
                return true;
            }
        }
        return false;
    }
} // namespace

std::vector<OutputDevice> ListOutputDevices() {
    std::vector<OutputDevice> Devices;
    if constexpr (!bOutputDeviceChoice) {
        return Devices; // Android: no device picker (ADR-0262); the system routes media audio
    }
    ma_context Context;
    if (ma_context_init(nullptr, 0, nullptr, &Context) != MA_SUCCESS) {
        return Devices;
    }
    ma_device_info* Infos = nullptr;
    ma_uint32 Count = 0;
    if (ma_context_get_devices(&Context, &Infos, &Count, nullptr, nullptr) == MA_SUCCESS) {
        for (ma_uint32 I = 0; I < Count; ++I) {
            Devices.push_back({DeviceIdToHex(Infos[I].id), Infos[I].name, Infos[I].isDefault != 0});
        }
    }
    ma_context_uninit(&Context);
    return Devices;
}

const char* PlayerStateName(const PlayerState State) {
    switch (State) {
        case PlayerState::Idle:      return "Idle";
        case PlayerState::Loading:   return "Loading";
        case PlayerState::Buffering: return "Buffering";
        case PlayerState::Playing:   return "Playing";
        case PlayerState::Paused:    return "Paused";
        case PlayerState::Ended:     return "Ended";
        case PlayerState::Error:     return "Error";
    }
    return "Unknown";
}

Player::Player(PlayerOptions InOptions) : Options(InOptions) {}

Player::~Player() {
    Stop();
}

void Player::SetStateCallback(StateCallback Callback) {
    std::scoped_lock Lock(CallbackMutex);
    OnState = std::move(Callback);
}

void Player::SetState(const PlayerState NewState) {
    if (State.exchange(NewState) == NewState) {
        return;
    }
    YTM_LOG(LogAudio, Debug, "Player state -> {}", PlayerStateName(NewState));
    StateCallback Callback;
    {
        std::scoped_lock Lock(CallbackMutex);
        Callback = OnState;
    }
    if (Callback) {
        Callback(NewState);
    }
}

void Player::SetVolume(const float Linear) {
    // std::clamp passes a NaN straight through; a non-finite volume means silence (R-07).
    const float Clamped = std::isfinite(Linear) ? std::clamp(Linear, 0.0f, 1.0f) : 0.0f;
    Volume.store(Clamped);
    // Cubic curve: perceptually even steps on a linear slider.
    Gain.store(Clamped * Clamped * Clamped);
}

void Player::PublishPosition(const long long BaseMs, const std::uint64_t Frames) {
    // Seqlock writer (one writer only): odd while the pair is being changed.
    const std::uint32_t Seq = PositionSeq.load(std::memory_order_relaxed);
    PositionSeq.store(Seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    BasePositionMs.store(BaseMs, std::memory_order_relaxed);
    FramesSinceBase.store(Frames, std::memory_order_relaxed);
    PositionSeq.store(Seq + 2, std::memory_order_release);
}

std::chrono::milliseconds Player::GetPosition() const {
    // Seqlock reader: the base and the frame count always come from the same update. Reading
    // them one at a time could pair a seek's new base with the old track's frame count.
    long long BaseMs = 0;
    std::uint64_t Frames = 0;
    for (;;) {
        const std::uint32_t Before = PositionSeq.load(std::memory_order_acquire);
        if ((Before & 1u) != 0) {
            std::this_thread::yield(); // the callback is mid-update (a few instructions)
            continue;
        }
        BaseMs = BasePositionMs.load(std::memory_order_relaxed);
        Frames = FramesSinceBase.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (PositionSeq.load(std::memory_order_relaxed) == Before) {
            break;
        }
    }
    const auto Rate = SampleRate.load();
    return std::chrono::milliseconds{BaseMs + static_cast<long long>(Frames * 1000 / (Rate ? Rate : 1))};
}

void Player::SetPlaybackRate(const double Rate) {
    PlaybackRate.store(std::isfinite(Rate) ? std::clamp(Rate, 0.5, 2.0) : 1.0); // a NaN would pass std::clamp
}

void Player::SetTrackLoudnessDb(const float LoudnessDb) {
    NormalisationGain.store(LoudnessGain(LoudnessDb));
}

void Player::RenderAudio(float* Out, const std::uint32_t FrameCount) {
    const std::uint32_t Ch = Channels.load(std::memory_order_relaxed);
    const std::size_t Samples = static_cast<std::size_t>(FrameCount) * Ch;
    SpscRing* R = Ring.get();
    if (!R) {
        std::fill(Out, Out + Samples, 0.0f);
        return;
    }
    R->Read(Out, 0); // performs any pending flush (seek) first
    if (const std::uint64_t Flushes = R->GetFlushCount(); Flushes != SeenFlushes) {
        SeenFlushes = Flushes;
        Resampler->Reset(); // drop pre-seek history so no stale audio leaks out
        Limiter.Reset();    // the gain reduction belonged to the audio before the seek
        ConsumedSinceFlush = 0;
        // The only flush is a seek's: the clock restarts at its target with the ring's new audio.
        PublishPosition(PendingSeekBaseMs.load(std::memory_order_acquire), 0);
    }
    if (!bOutputRunning.load(std::memory_order_acquire)) {
        std::fill(Out, Out + Samples, 0.0f);
        return;
    }

    // Always through the resampler: transparent at 1.0, up to 2% either way for Jam drift correction.
    const double Rate = PlaybackRate.load(std::memory_order_relaxed);
    const auto Pull = [R, Ch](float* Dst, const std::size_t MaxFrames) { return R->Read(Dst, MaxFrames * Ch) / Ch; };
    std::size_t Produced = 0;
    while (Produced < FrameCount) {
        const std::size_t Block = std::min<std::size_t>(FrameCount - Produced, ResamplerBlockFrames);
        const std::size_t Got = Resampler->Process(Pull, Out + Produced * Ch, Block, Rate);
        // The position clock counts media time (source frames consumed), not wall time.
        const std::uint64_t Consumed = Resampler->GetConsumedFrames();
        const std::uint64_t Boundary = PendingBoundary.load(std::memory_order_acquire);
        if (Boundary != UINT64_MAX && ConsumedSinceFlush + Consumed >= Boundary) {
            // The queued track just became audible. Remember where the old track's clock stood
            // (its play counts up to here), switch to the new track's loudness gain, and restart
            // the clock at the new track's first sample. Atomics only (real-time thread).
            const std::uint64_t OldFrames = FramesSinceBase.load(std::memory_order_relaxed) + (Boundary > ConsumedSinceFlush ? Boundary - ConsumedSinceFlush : 0);
            const std::uint32_t ClockRate = SampleRate.load(std::memory_order_relaxed);
            HandOverPositionMs.store(BasePositionMs.load(std::memory_order_relaxed) + static_cast<long long>(OldFrames * 1000 / (ClockRate ? ClockRate : 1)),
                                     std::memory_order_relaxed);
            if (const float NextGain = PendingNormalisationGain.exchange(std::numeric_limits<float>::quiet_NaN(), std::memory_order_acq_rel); !std::isnan(NextGain)) {
                NormalisationGain.store(NextGain, std::memory_order_relaxed);
            }
            PublishPosition(0, ConsumedSinceFlush + Consumed - Boundary);
            PendingBoundary.store(UINT64_MAX, std::memory_order_release);
            bTrackChanged.store(true, std::memory_order_release);
        } else if (Consumed > 0) {
            PublishPosition(BasePositionMs.load(std::memory_order_relaxed), FramesSinceBase.load(std::memory_order_relaxed) + Consumed);
        }
        ConsumedSinceFlush += Consumed;
        Produced += Got;
        if (Got < Block) {
            break;
        }
    }

    // Visualizer tap (v12): post-mix (crossfade is mixed on the decode thread), before volume and
    // normalisation, so it doesn't fade out with the volume slider. One relaxed load when off.
    if (Produced > 0 && Tap.IsEnabled()) {
        Tap.Push(Out, Produced, Ch);
    }

    // Volume x loudness gain, then the limiter (plan 4.6, ADR-0235): the +6 dB boost of a quiet
    // track, or a decoder overshoot, never reaches the device as a sample at or over full scale.
    // Under the ceiling this is exactly the plain multiply. Real-time safe: no allocation, no locks.
    const float G = Gain.load(std::memory_order_relaxed) * NormalisationGain.load(std::memory_order_relaxed);
    Limiter.Process(Out, Produced, Ch, G);
    if (Produced < FrameCount) {
        std::fill(Out + Produced * Ch, Out + Samples, 0.0f);
        if (!bDecodeFinished.load(std::memory_order_acquire)) {
            Underruns.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void Player::StartDevice(const PcmFormat& Format) {
    if (Options.bManualOutput) {
        return; // the owner calls RenderAudio itself
    }
    if (!Options.bNullOutput && !OutputAllowed()) {
        SetState(PlayerState::Error);
        return;
    }
    auto* Bundle = new DeviceBundle();
    ma_device_config Config = ma_device_config_init(ma_device_type_playback);
    Config.playback.format = ma_format_f32;
    Config.playback.channels = Format.Channels;
    Config.sampleRate = Format.SampleRate;
    Config.dataCallback = &DataCallback;
    Config.pUserData = this;

    ma_result Result;
    if (Options.bNullOutput) {
        const ma_backend Backends[] = {ma_backend_null};
        Result = ma_context_init(Backends, 1, nullptr, &Bundle->Context);
        if (Result == MA_SUCCESS) {
            Bundle->bHasContext = true;
            Result = ma_device_init(&Bundle->Context, &Config, &Bundle->Device);
        }
    } else if constexpr (!bOutputDeviceChoice) {
        // Android (ADR-0256, ADR-0262): AAudio only, the system default route, shared mode, and
        // tagged as music so the system applies media volume, focus and routing. DeviceId and
        // bExclusive are ignored: the system output switcher is the device picker there.
        const ma_backend Backends[] = {ma_backend_aaudio};
        Config.aaudio.usage = ma_aaudio_usage_media;
        Config.aaudio.contentType = ma_aaudio_content_type_music;
        bExclusiveActive = false;
        Result = ma_context_init(Backends, 1, nullptr, &Bundle->Context);
        if (Result == MA_SUCCESS) {
            Bundle->bHasContext = true;
            Result = ma_device_init(&Bundle->Context, &Config, &Bundle->Device);
        }
    } else {
        Result = ma_context_init(nullptr, 0, nullptr, &Bundle->Context);
        if (Result == MA_SUCCESS) {
            Bundle->bHasContext = true;
            ma_device_id Chosen{};
            if (!Options.DeviceId.empty()) {
                if (FindDeviceId(Bundle->Context, Options.DeviceId, Chosen)) {
                    Config.playback.pDeviceID = &Chosen;
                } else {
                    YTM_LOG(LogAudio, Warning, "Preferred output device not found; using the system default");
                }
            }
            // No explicit device = default device with WASAPI automatic stream routing, so
            // output follows Windows default-device changes (e.g. plugging in headphones).
            bExclusiveActive = false;
            if (Options.bExclusive) {
                Config.playback.shareMode = ma_share_mode_exclusive;
                Result = ma_device_init(&Bundle->Context, &Config, &Bundle->Device);
                if (Result == MA_SUCCESS) {
                    bExclusiveActive = true;
                    YTM_LOG(LogAudio, Info, "Audio output in WASAPI exclusive mode");
                } else {
                    YTM_LOG(LogAudio, Warning, "Exclusive mode refused by the device ({}); using shared mode", static_cast<int>(Result));
                    Config.playback.shareMode = ma_share_mode_shared;
                }
            }
            if (!bExclusiveActive) {
                Result = ma_device_init(&Bundle->Context, &Config, &Bundle->Device);
            }
        }
    }
    if (Result != MA_SUCCESS || ma_device_start(&Bundle->Device) != MA_SUCCESS) {
        YTM_LOG(LogAudio, Error, "Audio device failed to start ({})", static_cast<int>(Result));
        if (Bundle->bHasContext) { ma_context_uninit(&Bundle->Context); }
        delete Bundle;
        SetState(PlayerState::Error);
        return;
    }
    Device = Bundle;
    YTM_LOG(LogAudio, Info, "Audio output started: {} Hz, {} ch{}", Format.SampleRate, Format.Channels, Options.bNullOutput ? " (null backend)" : "");
}

void Player::SetOutputDevice(const std::string& DeviceId) {
    if (Options.DeviceId == DeviceId) {
        return;
    }
    Options.DeviceId = DeviceId;
    if (!Device) {
        return; // applies from the next Load
    }
    // Reopen with the current format. The ring keeps its audio, so nothing is skipped: the
    // callback just pauses for the few ms the new device takes to start.
    StopDevice();
    StartDevice(PcmFormat{.SampleRate = SampleRate.load(), .Channels = Channels.load()});
    YTM_LOG(LogAudio, Info, "Output device switched ({})", DeviceId.empty() ? "system default" : "chosen device");
}

void Player::StopDevice() {
    auto* Bundle = static_cast<DeviceBundle*>(Device);
    if (!Bundle) {
        return;
    }
    ma_device_uninit(&Bundle->Device);
    if (Bundle->bHasContext) {
        ma_context_uninit(&Bundle->Context);
    }
    delete Bundle;
    Device = nullptr;
}

Result<void> Player::Load(std::unique_ptr<IAudioDecoder> InDecoder) {
    if (!InDecoder) {
        return MakeError(ErrorCode::InvalidArgument, "null decoder");
    }
    Stop();
    SetState(PlayerState::Loading);
    const PcmFormat Format = InDecoder->GetFormat();
    {
        std::scoped_lock Lock(ControlMutex);
        Decoder = std::move(InDecoder);
        PendingSeekMs = -1;
        bNextCommitted = false;
        bEndCommitted = false;
        Ring = std::make_unique<SpscRing>(static_cast<std::size_t>(Format.SampleRate) * Format.Channels *
                                          static_cast<std::size_t>(std::max<long long>(Options.BufferLength.count(), 250)) / 1000);
    }
    Channels.store(Format.Channels);
    SampleRate.store(Format.SampleRate);
    Tap.SetSampleRate(Format.SampleRate);
    Limiter.Prepare(Format.SampleRate); // the device is stopped here, so the callback is not running
    Resampler = std::make_unique<VariableRateResampler>(Format.Channels, ResamplerBlockFrames);
    SeenFlushes = 0;
    ConsumedSinceFlush = 0;
    PendingBoundary.store(UINT64_MAX);
    bTrackChanged.store(false);
    PendingNormalisationGain.store(std::numeric_limits<float>::quiet_NaN());
    HandOverPositionMs.store(0);
    DurationMs.store(Decoder->GetDuration().count());
    PendingSeekBaseMs.store(0);
    PublishPosition(0, 0); // no device is running yet, so this is the only writer
    Underruns.store(0);
    bDecodeFinished.store(false);
    bOutputRunning.store(false);

    StartDevice(Format);
    if (State.load() == PlayerState::Error) {
        return MakeError(ErrorCode::DeviceError, "audio device unavailable");
    }
    SetState(PlayerState::Buffering);
    DecodeThread = std::jthread([this](std::stop_token Token) { DecodeLoop(Token); });
    return {};
}

bool Player::OutputAllowed() const {
    if (!Options.OutputGate || Options.bManualOutput) {
        return true;
    }
    if (Options.OutputGate()) {
        return true;
    }
    YTM_LOG(LogAudio, Warning, "Audio output not opened: the platform refused it (no foreground media service)");
    return false;
}

void Player::Play() {
    if (!Ring) {
        return;
    }
    if (State.load() == PlayerState::Ended) {
        Seek(std::chrono::milliseconds{0});
    }
    if constexpr (bStopStreamWhenPaused) {
        // Restart the stream Pause stopped, through the gate again (ADR-0331).
        if (auto* Bundle = static_cast<DeviceBundle*>(Device); Bundle && ma_device_is_started(&Bundle->Device) == MA_FALSE) {
            if (!OutputAllowed() || ma_device_start(&Bundle->Device) != MA_SUCCESS) {
                YTM_LOG(LogAudio, Error, "Audio output could not restart after a pause");
                SetState(PlayerState::Paused);
                return;
            }
        }
    }
    bOutputRunning.store(true, std::memory_order_release);
    SetState(PlayerState::Playing);
}

void Player::Pause() {
    if (!Ring) {
        return;
    }
    bOutputRunning.store(false, std::memory_order_release);
    if constexpr (bStopStreamWhenPaused) {
        // Android (ADR-0331): a started AAudio stream keeps the audio HAL and its wake lock busy
        // with silence, so a pause stops it; the ring and position stay as they are.
        if (auto* Bundle = static_cast<DeviceBundle*>(Device); Bundle && !Options.bNullOutput) {
            ma_device_stop(&Bundle->Device);
        }
    }
    SetState(PlayerState::Paused);
}

void Player::Seek(const std::chrono::milliseconds Position) {
    {
        std::scoped_lock Lock(ControlMutex);
        if (!Decoder) {
            return;
        }
        const long long Duration = DurationMs.load();
        PendingSeekMs = std::clamp<long long>(Position.count(), 0, Duration > 0 ? Duration : Position.count());
    }
    ControlCv.notify_all();
}

void Player::Stop() {
    if (DecodeThread.joinable()) {
        DecodeThread.request_stop();
        ControlCv.notify_all();
        DecodeThread.join();
    }
    bOutputRunning.store(false);
    StopDevice();
    {
        std::scoped_lock Lock(ControlMutex);
        Decoder.reset();
        NextDecoder.reset();
        PreviousDecoder.reset();
        Ring.reset();
        PendingSeekMs = -1;
        bNextCommitted = false;
        bEndCommitted = false;
    }
    PendingNormalisationGain.store(std::numeric_limits<float>::quiet_NaN());
    if (State.load() != PlayerState::Idle) {
        SetState(PlayerState::Idle);
    }
}

void Player::SetCrossfade(const std::chrono::milliseconds Length) {
    CrossfadeMs.store(std::clamp<long long>(Length.count(), 0, 12'000));
}

void Player::SetTrackChangedCallback(std::function<void()> Callback) {
    std::scoped_lock Lock(CallbackMutex);
    OnTrackChanged = std::move(Callback);
}

Result<void> Player::QueueNext(std::unique_ptr<IAudioDecoder> Next, const std::optional<float> LoudnessDb) {
    if (!Next) {
        return MakeError(ErrorCode::InvalidArgument, "null decoder");
    }
    const PcmFormat Format = Next->GetFormat();
    if (Format.SampleRate != SampleRate.load() || Format.Channels != Channels.load()) {
        // Same-format requirement keeps the shared ring and resampler valid. YTM AAC is always 44.1k stereo.
        return MakeError(ErrorCode::InvalidArgument, "queued track has a different PCM format");
    }
    {
        std::scoped_lock Lock(ControlMutex);
        if (!Decoder) {
            return MakeError(ErrorCode::InvalidState, "nothing loaded");
        }
        // A fade under way uses NextDecoder outside the lock; a hand-over written but not yet
        // audible may still swap back on a seek; an Ended track is the controller's to advance.
        if (bNextCommitted || PreviousDecoder || bEndCommitted) {
            return MakeError(ErrorCode::InvalidState, "the transition to the next track has already started");
        }
        NextDecoder = std::move(Next);
        // No boundary is armed while nothing is committed, so the callback can't consume this early.
        PendingNormalisationGain.store(LoudnessDb ? LoudnessGain(*LoudnessDb) : std::numeric_limits<float>::quiet_NaN());
        bDecodeFinished.store(false);
    }
    ControlCv.notify_all();
    return {};
}

bool Player::CancelNext() {
    std::unique_ptr<IAudioDecoder> Dropped; // destroyed outside the lock
    {
        std::scoped_lock Lock(ControlMutex);
        if (bNextCommitted || PreviousDecoder) {
            return false;
        }
        Dropped = std::move(NextDecoder);
        PendingNormalisationGain.store(std::numeric_limits<float>::quiet_NaN());
    }
    return true;
}

bool Player::HasQueuedNext() const {
    std::scoped_lock Lock(ControlMutex);
    return NextDecoder != nullptr || PreviousDecoder != nullptr;
}

bool Player::WriteAll(const std::stop_token& Token, const float* Samples, const std::size_t Count) {
    std::size_t Written = 0;
    while (Written < Count) {
        Written += Ring->Write(Samples + Written, Count - Written);
        if (Written < Count) {
            std::unique_lock Lock(ControlMutex);
            ControlCv.wait_for(Lock, Token, std::chrono::milliseconds{10}, [this] { return PendingSeekMs >= 0; });
            if (Token.stop_requested() || PendingSeekMs >= 0) {
                return false;
            }
        }
    }
    return true;
}

void Player::DecodeLoop(const std::stop_token Token) {
    const std::uint32_t Ch = Channels.load();
    const std::uint32_t Rate = SampleRate.load();
    std::vector<float> A;         // current track: decoded, not yet written
    std::size_t AOffset = 0;
    std::vector<float> B;         // next track during a crossfade
    std::size_t BOffset = 0;
    std::uint64_t WrittenSinceFlush = 0;    // frames written to the ring since the last flush
    std::uint64_t CurrentFramesWritten = 0; // frames of the current track written
    bool bCurrentEnded = false;
    bool bFading = false;                   // mixing the next track into the current tail (bNextCommitted is set)
    std::uint64_t FadeFrames = 0;
    std::uint64_t FadeDone = 0;
    // The callback applies the next track's loudness gain from the fade's first sample on, so the
    // ending track is pre-scaled by (its gain / the next one's) to keep its own level.
    float FadeOutScale = 1.0f;
    std::vector<float> Mix;

    const auto TotalFramesOf = [Rate](const IAudioDecoder& D) {
        return static_cast<std::uint64_t>(std::max<long long>(D.GetDuration().count(), 0)) * Rate / 1000;
    };

    while (!Token.stop_requested()) {
        // --- The callback crossed a track boundary: promote metadata, notify ---
        if (bTrackChanged.exchange(false)) {
            {
                std::scoped_lock Lock(ControlMutex);
                PreviousDecoder.reset();
                // Mid-fade the new track is audible before the hand-over, while it is still NextDecoder.
                const IAudioDecoder* Audible = bNextCommitted && NextDecoder ? NextDecoder.get() : Decoder.get();
                DurationMs.store(Audible->GetDuration().count());
            }
            std::function<void()> Callback;
            {
                std::scoped_lock Lock(CallbackMutex);
                Callback = OnTrackChanged;
            }
            if (Callback) {
                Callback();
            }
        }

        // --- Seek ---
        long long SeekTo = -1;
        {
            std::scoped_lock Lock(ControlMutex);
            std::swap(SeekTo, PendingSeekMs);
            if (SeekTo >= 0) {
                // Did the callback already reach the boundary? Then the user sees (and seeks in) the new track.
                const bool bCrossed = PendingBoundary.load() == UINT64_MAX;
                if (PreviousDecoder) {
                    if (!bCrossed) {
                        // The seek arrived before the queued track became audible, so it targets the old track.
                        // Rewind the already-started next track so it plays from its beginning later.
                        if (const auto Rewound = Decoder->Seek(std::chrono::milliseconds{0}); !Rewound) {
                            YTM_LOG(LogAudio, Warning, "Could not rewind queued track: {}", Rewound.error().ToString());
                        }
                        NextDecoder = std::move(Decoder);
                        Decoder = std::move(PreviousDecoder);
                    } else {
                        PreviousDecoder.reset();
                    }
                } else if (bNextCommitted && NextDecoder) {
                    if (bCrossed) {
                        // Mid-fade, after the next track became current: the seek is in it, and the old tail is dropped.
                        Decoder = std::move(NextDecoder);
                    } else if (const auto Rewound = NextDecoder->Seek(std::chrono::milliseconds{0}); !Rewound) {
                        // Mid-fade but not audible yet: the seek is in the old track; the fade starts over later.
                        YTM_LOG(LogAudio, Warning, "Could not rewind queued track after seek: {}", Rewound.error().ToString());
                    }
                }
                bNextCommitted = false;
                bEndCommitted = false;
            }
        }
        if (SeekTo >= 0) {
            if (Result<std::chrono::milliseconds> Seeked = Decoder->Seek(std::chrono::milliseconds{SeekTo}); !Seeked) {
                YTM_LOG(LogAudio, Error, "Seek failed: {}", Seeked.error().ToString());
                SetState(PlayerState::Error);
                return;
            }
            A.clear(); AOffset = 0; B.clear(); BOffset = 0;
            bFading = false; bCurrentEnded = false; FadeDone = 0;
            PendingBoundary.store(UINT64_MAX);
            PendingSeekBaseMs.store(SeekTo, std::memory_order_release); // the callback restarts the clock with the flush
            Ring->RequestFlush();
            while (Ring->IsFlushPending() && !Token.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            WrittenSinceFlush = 0;
            CurrentFramesWritten = static_cast<std::uint64_t>(SeekTo) * Rate / 1000;
            bDecodeFinished.store(false);
            if (State.load() == PlayerState::Ended) {
                SetState(bOutputRunning.load() ? PlayerState::Playing : PlayerState::Paused);
            }
            continue;
        }

        // --- Everything written: wait for the device to drain, then report Ended ---
        if (bDecodeFinished.load()) {
            bool bEnd = false;
            {
                std::scoped_lock Lock(ControlMutex);
                if (NextDecoder) {
                    bDecodeFinished.store(false); // queued while the tail drained: hand over below
                } else if (!bEndCommitted && Ring->Size() == 0 && State.load() == PlayerState::Playing && PendingBoundary.load() == UINT64_MAX) {
                    bEndCommitted = true; // from here a late QueueNext is refused
                    bEnd = true;
                }
            }
            if (bEnd) {
                bOutputRunning.store(false);
                SetState(PlayerState::Ended);
            }
            if (bDecodeFinished.load()) {
                std::unique_lock Lock(ControlMutex);
                ControlCv.wait_for(Lock, Token, std::chrono::milliseconds{20}, [this] { return PendingSeekMs >= 0 || bTrackChanged.load() || NextDecoder != nullptr; });
            }
            continue;
        }

        // --- Refill the current track ---
        if (AOffset >= A.size() && !bCurrentEnded) {
            A.clear(); AOffset = 0;
            Result<std::size_t> Frames = Decoder->DecodeNext(A);
            if (!Frames) {
                YTM_LOG(LogAudio, Error, "Decode failed: {}", Frames.error().ToString());
                SetState(PlayerState::Error);
                return;
            }
            bCurrentEnded = (*Frames == 0);
        }

        // --- Begin a crossfade once the current tail is within the fade length ---
        // Decided under the lock: from here on the decode thread uses NextDecoder outside it, so
        // QueueNext/CancelNext refuse (bNextCommitted) until the hand-over.
        const auto RequestedFade = static_cast<std::uint64_t>(CrossfadeMs.load()) * Rate / 1000;
        if (!bFading && !bCurrentEnded && RequestedFade > 0) {
            std::scoped_lock Lock(ControlMutex);
            if (NextDecoder && !bNextCommitted) {
                const std::uint64_t Total = TotalFramesOf(*Decoder);
                // Never more than half of either track (ADR-0247): a short song isn't mostly overlap.
                const std::uint64_t Length = Crossfade::EffectiveFrames(RequestedFade, Total, TotalFramesOf(*NextDecoder));
                if (Length > 0 && Total > Length && CurrentFramesWritten + Length >= Total) {
                    bFading = true;
                    bNextCommitted = true;
                    // The decoder can run past its declared duration (or the track was queued late):
                    // Total - CurrentFramesWritten would wrap to ~2^64, the fade-in would stay silent
                    // and the next track's opening would be lost under the old one. Fade over the
                    // set length instead; the old track is silent after it until it runs out.
                    FadeFrames = CurrentFramesWritten < Total ? Total - CurrentFramesWritten : Length;
                    FadeDone = 0;
                    const float NextGain = PendingNormalisationGain.load();
                    const float CurrentGain = NormalisationGain.load();
                    FadeOutScale = std::isnan(NextGain) || NextGain <= 0.0f ? 1.0f : CurrentGain / NextGain;
                    PendingBoundary.store(WrittenSinceFlush); // the new track's clock starts with the fade
                }
            }
        }

        // --- Hand-over: current track exhausted (gapless, or end of a fade) ---
        if (bCurrentEnded && AOffset >= A.size()) {
            std::scoped_lock Lock(ControlMutex);
            if (!NextDecoder) {
                bDecodeFinished.store(true);
                continue;
            }
            if (!bNextCommitted) {
                PendingBoundary.store(WrittenSinceFlush); // gapless: the next track starts right after the last sample
            }
            if (PendingBoundary.load() != UINT64_MAX) {
                PreviousDecoder = std::move(Decoder); // still audible: a seek before the boundary swaps back
            } else {
                Decoder.reset(); // a fade that is already audible: nothing can go back to the old track
            }
            Decoder = std::move(NextDecoder);
            // After a fade, B holds the new track's decoded-but-unwritten audio: carry it over.
            A = std::move(B);
            AOffset = BOffset;
            B.clear();
            BOffset = 0;
            CurrentFramesWritten = bNextCommitted ? FadeDone : 0;
            bCurrentEnded = false;
            bFading = false;
            bNextCommitted = false;
            continue;
        }

        if (!bFading) {
            const std::size_t Count = A.size() - AOffset;
            if (!WriteAll(Token, A.data() + AOffset, Count)) {
                continue; // interrupted by seek/stop
            }
            AOffset += Count;
            WrittenSinceFlush += Count / Ch;
            CurrentFramesWritten += Count / Ch;
            continue;
        }

        // --- Crossfading: equal-power mix of the current tail and the next head ---
        // NextDecoder is ours while bNextCommitted (no other thread replaces or drops it).
        if (BOffset >= B.size()) {
            B.clear();
            BOffset = 0;
            if (NextDecoder->DecodeNext(B).value_or(0) == 0) {
                bFading = false; // next track shorter than the fade (or unreadable): the old one finishes unmixed
                continue;
            }
        }
        const std::size_t Frames = std::min(A.size() - AOffset, B.size() - BOffset) / Ch;
        Mix.resize(Frames * Ch); // decode thread: allocation is fine here, never in the callback
        const double Denominator = static_cast<double>(std::max<std::uint64_t>(FadeFrames, 1));
        for (std::size_t F = 0; F < Frames; ++F) {
            const Crossfade::Gains G = Crossfade::EqualPower(static_cast<double>(FadeDone + F) / Denominator);
            const float GainOut = G.Out * FadeOutScale;
            for (std::uint32_t C = 0; C < Ch; ++C) {
                Mix[F * Ch + C] = A[AOffset + F * Ch + C] * GainOut + B[BOffset + F * Ch + C] * G.In;
            }
        }
        if (!WriteAll(Token, Mix.data(), Mix.size())) {
            continue;
        }
        AOffset += Frames * Ch;
        BOffset += Frames * Ch;
        FadeDone += Frames;
        WrittenSinceFlush += Frames;
        CurrentFramesWritten += Frames;
    }
}

} // namespace unsignedhx
