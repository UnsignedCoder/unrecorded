#include "engine/Public/Audio/Player.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "engine/Private/Audio/MiniaudioConfig.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    struct DeviceBundle {
        ma_context Context{};
        ma_device Device{};
        bool bHasContext = false;
    };

    void DataCallback(ma_device* Device, void* Output, const void*, const ma_uint32 FrameCount) {
        static_cast<Player*>(Device->pUserData)->RenderAudio(static_cast<float*>(Output), FrameCount);
    }
} // namespace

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
    const float Clamped = std::clamp(Linear, 0.0f, 1.0f);
    Volume.store(Clamped);
    // Cubic curve: perceptually even steps on a linear slider.
    Gain.store(Clamped * Clamped * Clamped);
}

std::chrono::milliseconds Player::GetPosition() const {
    const auto Frames = FramesSinceBase.load(std::memory_order_acquire);
    const auto Rate = SampleRate.load();
    return std::chrono::milliseconds{BasePositionMs.load() + static_cast<long long>(Frames * 1000 / (Rate ? Rate : 1))};
}

void Player::RenderAudio(float* Out, const std::uint32_t FrameCount) {
    const std::uint32_t Ch = Channels.load(std::memory_order_relaxed);
    const std::size_t Samples = static_cast<std::size_t>(FrameCount) * Ch;
    SpscRing* R = Ring.get();
    if (!R || !bOutputRunning.load(std::memory_order_acquire)) {
        if (R) {
            R->Read(Out, 0); // still honour flush requests while paused
        }
        std::fill(Out, Out + Samples, 0.0f);
        return;
    }
    const std::size_t Got = R->Read(Out, Samples);
    const float G = Gain.load(std::memory_order_relaxed);
    if (G != 1.0f) {
        for (std::size_t I = 0; I < Got; ++I) {
            Out[I] *= G;
        }
    }
    if (Got < Samples) {
        std::fill(Out + Got, Out + Samples, 0.0f);
        if (!bDecodeFinished.load(std::memory_order_acquire)) {
            Underruns.fetch_add(1, std::memory_order_relaxed);
        }
    }
    FramesSinceBase.fetch_add(Got / Ch, std::memory_order_release);
}

void Player::StartDevice(const PcmFormat& Format) {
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
    } else {
        Result = ma_device_init(nullptr, &Config, &Bundle->Device);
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
        Ring = std::make_unique<SpscRing>(static_cast<std::size_t>(Format.SampleRate) * Format.Channels *
                                          static_cast<std::size_t>(std::max<long long>(Options.BufferLength.count(), 250)) / 1000);
    }
    Channels.store(Format.Channels);
    SampleRate.store(Format.SampleRate);
    DurationMs.store(Decoder->GetDuration().count());
    BasePositionMs.store(0);
    FramesSinceBase.store(0);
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

void Player::Play() {
    if (!Ring) {
        return;
    }
    if (State.load() == PlayerState::Ended) {
        Seek(std::chrono::milliseconds{0});
    }
    bOutputRunning.store(true, std::memory_order_release);
    SetState(PlayerState::Playing);
}

void Player::Pause() {
    if (!Ring) {
        return;
    }
    bOutputRunning.store(false, std::memory_order_release);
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
        Ring.reset();
        PendingSeekMs = -1;
    }
    if (State.load() != PlayerState::Idle) {
        SetState(PlayerState::Idle);
    }
}

void Player::DecodeLoop(const std::stop_token Token) {
    std::vector<float> Chunk;
    Chunk.reserve(8192);
    std::size_t ChunkOffset = 0; // samples of Chunk already written to the ring

    while (!Token.stop_requested()) {
        long long SeekTo = -1;
        {
            std::scoped_lock Lock(ControlMutex);
            std::swap(SeekTo, PendingSeekMs);
        }

        if (SeekTo >= 0) {
            if (Result<std::chrono::milliseconds> Seeked = Decoder->Seek(std::chrono::milliseconds{SeekTo}); !Seeked) {
                YTM_LOG(LogAudio, Error, "Seek failed: {}", Seeked.error().ToString());
                SetState(PlayerState::Error);
                return;
            }
            Chunk.clear();
            ChunkOffset = 0;
            Ring->RequestFlush();
            // The audio callback performs the flush (it owns the read index). Wait for it.
            while (Ring->IsFlushPending() && !Token.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            BasePositionMs.store(SeekTo);
            FramesSinceBase.store(0, std::memory_order_release);
            bDecodeFinished.store(false);
            if (State.load() == PlayerState::Ended) {
                SetState(bOutputRunning.load() ? PlayerState::Playing : PlayerState::Paused);
            }
            continue;
        }

        if (bDecodeFinished.load()) {
            // Everything decoded: report Ended once the device has drained the buffer.
            if (Ring->Size() == 0 && State.load() == PlayerState::Playing) {
                bOutputRunning.store(false);
                SetState(PlayerState::Ended);
            }
            std::unique_lock Lock(ControlMutex);
            ControlCv.wait_for(Lock, Token, std::chrono::milliseconds{20}, [this] { return PendingSeekMs >= 0; });
            continue;
        }

        if (ChunkOffset >= Chunk.size()) {
            Chunk.clear();
            ChunkOffset = 0;
            Result<std::size_t> Frames = Decoder->DecodeNext(Chunk);
            if (!Frames) {
                YTM_LOG(LogAudio, Error, "Decode failed: {}", Frames.error().ToString());
                SetState(PlayerState::Error);
                return;
            }
            if (*Frames == 0) {
                bDecodeFinished.store(true);
                continue;
            }
        }

        ChunkOffset += Ring->Write(Chunk.data() + ChunkOffset, Chunk.size() - ChunkOffset);
        if (ChunkOffset < Chunk.size()) {
            // Ring full: wait a little (or until a seek/stop arrives).
            std::unique_lock Lock(ControlMutex);
            ControlCv.wait_for(Lock, Token, std::chrono::milliseconds{10}, [this] { return PendingSeekMs >= 0; });
        }
    }
}

} // namespace unsignedhx
