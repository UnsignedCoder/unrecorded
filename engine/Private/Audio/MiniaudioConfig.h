#pragma once
// Single place that configures miniaudio (audited 0.11.26, docs/DEPENDENCIES.md). Every TU
// that includes miniaudio.h must include this first so the configuration is identical.
// Only device I/O is compiled: no decoders (CVE-2024-41147 was in the FLAC decoder),
// no encoders, no generators, no engine/node graph/resource manager.
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
// One real backend per platform: WASAPI on Windows, AAudio on Android (minSdk 30, so OpenSL ES
// is never needed; ADR-0256). The null backend serves PlayerOptions::bNullOutput (tests and
// headless tools) only; Player never falls back to it for real output.
#if defined(__ANDROID__)
#define MA_ENABLE_AAUDIO
#else
#define MA_ENABLE_WASAPI
#endif
#define MA_ENABLE_NULL

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <miniaudio.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace unsignedhx {
    /**
     * @brief Whether this platform lets the user pick the output device and exclusive mode.
     *
     * Android routes media audio itself (the system output switcher is the picker) and has no
     * exclusive mode for media apps, so both are compiled out there (ADR-0256, ADR-0262):
     * ListOutputDevices() is empty, and PlayerOptions::DeviceId and bExclusive are ignored.
     */
    inline constexpr bool bOutputDeviceChoice =
#if defined(__ANDROID__)
        false;
#else
        true;
#endif

    /**
     * @brief Whether Player::Pause stops the output stream (and Play restarts it). On Android a
     *        started AAudio stream holds the audio HAL's wake lock even while it plays silence, so
     *        a paused player must not keep it running (ADR-0331). The desktop keeps the WASAPI
     *        stream running, as before.
     */
    inline constexpr bool bStopStreamWhenPaused = !bOutputDeviceChoice;
} // namespace unsignedhx
