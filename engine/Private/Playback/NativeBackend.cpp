#include "engine/Public/Playback/NativeBackend.h"

#include "engine/Public/Audio/AudioDecoder.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Stream/StreamSource.h"

namespace unsignedhx {

NativeBackend::NativeBackend(StreamResolver& InResolver, HttpClient& InHttp, PlayerOptions InOptions, const AudioQuality InQuality)
    : Resolver(InResolver), Http(InHttp), Quality(InQuality), Output(std::move(InOptions)) {}

Result<void> NativeBackend::Load(const std::string& VideoId) {
    Result<OpenedStream> Opened = OpenStream(Resolver, Http, VideoId, Quality);
    if (!Opened) {
        return std::unexpected(Opened.error());
    }
    // The decoder holds the byte source, which holds the URL lifecycle: nothing else to keep.
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(Opened->Source);
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    Output.SetTrackLoudnessDb(bNormalize.load() && Opened->Stream.LoudnessDb ? static_cast<float>(*Opened->Stream.LoudnessDb) : 0.0f);
    if (Result<void> Loaded = Output.Load(std::move(*Decoder)); !Loaded) {
        return Loaded;
    }
    CurrentStream = std::move(Opened->Stream);
    bTrackingValid = true;
    return {};
}

Result<void> NativeBackend::LoadSource(std::shared_ptr<IByteSource> Source) {
    Result<std::unique_ptr<IAudioDecoder>> Decoder = CreateMediaFoundationDecoder(std::move(Source));
    if (!Decoder) {
        return std::unexpected(Decoder.error());
    }
    Output.SetTrackLoudnessDb(0.0f); // TODO: store loudnessDb in the cache inventory so cached plays are normalised too
    if (Result<void> Loaded = Output.Load(std::move(*Decoder)); !Loaded) {
        return Loaded;
    }
    CurrentStream = ResolvedStream{};
    bTrackingValid = false;
    return {};
}

} // namespace unsignedhx
