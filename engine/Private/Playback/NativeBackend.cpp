#include "engine/Public/Playback/NativeBackend.h"

#include <algorithm>

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Audio/RangeFetcher.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Stream/StreamSource.h"

namespace unsignedhx {

float NativeBackend::TrackGainInputDb(const bool bNormalizeOn, const std::optional<double> LoudnessDb) {
    return bNormalizeOn && LoudnessDb ? static_cast<float>(*LoudnessDb) : 0.0f;
}

NativeBackend::NativeBackend(StreamResolver& InResolver, HttpClient& InHttp, PlayerOptions InOptions, const AudioQuality InQuality)
    : Resolver(InResolver), Http(InHttp), Quality(InQuality), Output(std::move(InOptions)) {}

Result<void> NativeBackend::Load(const std::string& VideoId) {
    Result<OpenedStream> Opened = OpenStream(Resolver, Http, VideoId, Quality);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    // The decoder holds the byte source, which holds the URL lifecycle. We keep a second
    // reference only to read its fetched ranges for the seek bar.
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(Opened->Source);
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    Output.SetTrackLoudnessDb(TrackGainInputDb(bNormalize.load(), Opened->Stream.LoudnessDb));
    Queued.reset(); // Load drops the Player's queued track too
    if (Result<void> Loaded = Output.Load(std::move(*Decoder)); !Loaded) {
        return Loaded;
    }
    CurrentStream = std::move(Opened->Stream);
    bTrackingValid = true;
    CurrentSource = std::move(Opened->Source);
    bFullyBuffered = false;
    return {};
}

Result<void> NativeBackend::LoadSource(std::shared_ptr<IByteSource> Source, const std::optional<double> LoudnessDb) {
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(std::move(Source));
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    // The cache keeps the loudness it was stored with, so a cached play is normalised like a
    // streamed one. A copy cached before that (no value) plays at 0 dB gain, as before.
    Output.SetTrackLoudnessDb(TrackGainInputDb(bNormalize.load(), LoudnessDb));
    Queued.reset();
    if (Result<void> Loaded = Output.Load(std::move(*Decoder)); !Loaded) {
        return Loaded;
    }
    CurrentStream = ResolvedStream{};
    bTrackingValid = false;
    CurrentSource.reset();
    bFullyBuffered = true;
    return {};
}

namespace {
    /** A next track opened by NativeBackend: the decoder and what the track brings along. */
    struct NativePrepared final : PreparedTrack {
        std::unique_ptr<IAudioDecoder> Decoder;
        /** Input to Player::QueueNext's loudness (0 = no gain), fixed when prepared. */
        float LoudnessInputDb = 0.0f;
        ResolvedStream Stream;
        std::shared_ptr<RangeFetcher> Source;
    };
} // namespace

void NativeBackend::Stop() {
    Output.Stop();
    Queued.reset();
}

Result<std::unique_ptr<PreparedTrack>> NativeBackend::PrepareNext(const std::string& VideoId) {
    // Touches only the resolver, the HTTP client and a new decoder: safe beside the playing track.
    Result<OpenedStream> Opened = OpenStream(Resolver, Http, VideoId, Quality);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(Opened->Source);
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    auto Prepared = std::make_unique<NativePrepared>();
    Prepared->Owner = this;
    Prepared->VideoId = VideoId;
    Prepared->Tracking = Opened->Stream.Tracking;
    Prepared->LoudnessInputDb = TrackGainInputDb(bNormalize.load(), Opened->Stream.LoudnessDb);
    Prepared->Decoder = std::move(*Decoder);
    Prepared->Stream = std::move(Opened->Stream);
    Prepared->Source = std::move(Opened->Source);
    return std::unique_ptr<PreparedTrack>(std::move(Prepared));
}

Result<std::unique_ptr<PreparedTrack>> NativeBackend::PrepareNextSource(const std::string& VideoId, std::shared_ptr<IByteSource> Source,
                                                                        const std::optional<double> LoudnessDb) {
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(std::move(Source));
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    auto Prepared = std::make_unique<NativePrepared>();
    Prepared->Owner = this;
    Prepared->VideoId = VideoId;
    Prepared->bFromCache = true;
    Prepared->LoudnessInputDb = TrackGainInputDb(bNormalize.load(), LoudnessDb);
    Prepared->Decoder = std::move(*Decoder);
    return std::unique_ptr<PreparedTrack>(std::move(Prepared));
}

Result<void> NativeBackend::QueueNext(std::unique_ptr<PreparedTrack> Next) {
    if (!Next || Next->Owner != this) {
        return MakeError(ErrorCode::InvalidArgument, "not a track this backend prepared");
    }
    auto* Native = static_cast<NativePrepared*>(Next.get());
    if (!Native->Decoder) {
        return MakeError(ErrorCode::InvalidArgument, "not a track this backend prepared");
    }
    if (Result<void> Queueing = Output.QueueNext(std::move(Native->Decoder), Native->LoudnessInputDb); !Queueing) {
        return Queueing;
    }
    Queued = QueuedDetails{.Stream = std::move(Native->Stream),
                           .bTrackingValid = !Native->bFromCache,
                           .Source = std::move(Native->Source),
                           .bFullyBuffered = Native->bFromCache};
    return {};
}

bool NativeBackend::CancelNext() {
    if (!Output.CancelNext()) {
        return false;
    }
    Queued.reset();
    return true;
}

void NativeBackend::AdoptNext() {
    if (!Queued) {
        return;
    }
    CurrentStream = std::move(Queued->Stream);
    bTrackingValid = Queued->bTrackingValid;
    CurrentSource = std::move(Queued->Source);
    bFullyBuffered = Queued->bFullyBuffered;
    Queued.reset();
}

std::vector<std::pair<double, double>> NativeBackend::GetBufferedRanges() const {
    if (bFullyBuffered) {
        return {{0.0, 1.0}};
    }
    if (!CurrentSource) {
        return {};
    }
    const std::optional<std::uint64_t> Total = CurrentSource->Size();
    if (!Total || *Total == 0) {
        return {};
    }
    // Byte ranges map to time linearly: close enough for an indicator (audio streams are near-CBR).
    std::vector<std::pair<double, double>> Out;
    for (const auto& [Start, End] : CurrentSource->GetBufferedRanges()) {
        Out.emplace_back(static_cast<double>(Start) / static_cast<double>(*Total), std::min(1.0, static_cast<double>(End) / static_cast<double>(*Total)));
    }
    return Out;
}

} // namespace unsignedhx
