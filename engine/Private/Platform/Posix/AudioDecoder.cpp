#include "engine/Public/Audio/AudioDecoder.h"

// POSIX half of CreatePlatformDecoder (ADR-0251). STUB: Android decodes with AMediaCodec over
// our MP4 parser (ADR-0256), which belongs in Private/Platform/Android/AudioDecoder.cpp and will
// replace this file there. Until then native playback fails per track with DecodeError.

namespace unsignedhx {

Result<std::unique_ptr<IAudioDecoder>> CreatePlatformDecoder(std::shared_ptr<IByteSource>) {
    return MakeError(ErrorCode::DecodeError, "no audio decoder on this platform yet");
}

} // namespace unsignedhx
