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
    if (Result<void> Loaded = Output.Load(std::move(*Decoder)); !Loaded) {
        return Loaded;
    }
    CurrentStream = ResolvedStream{};
    bTrackingValid = false;
    CurrentSource.reset();
    bFullyBuffered = true;
    return {};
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
