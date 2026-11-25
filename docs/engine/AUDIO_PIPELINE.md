# Audio pipeline

> **When to read this:** touching fetching, decoding, output devices, the player state machine, gapless/crossfade, loudness, rate control or playback reporting.

**Status:** Planned (Phase 4)

![Animated audio pipeline: compressed bytes flow from googlevideo through the fetcher and ring buffer to the decoder, PCM flows through rate control to WASAPI output, and chunks are written through to the encrypted cache](../diagrams/audio-pipeline.svg)

Green dots are compressed bytes (Opus/AAC) fetched in ranged chunks into a ring buffer with read-ahead. The FFmpeg decoder reads them through a custom `AVIOContext` and produces float32 PCM (blue), which passes through the RateController (±2%, used by the Jam) to miniaudio on WASAPI. Every fetched chunk is also written through to the encrypted cache (amber).

## Player state machine

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Loading: Play
    Loading --> Buffering: stream resolved
    Loading --> Error: resolve failed
    Buffering --> Playing: pre-roll filled
    Playing --> Buffering: stall
    Playing --> Paused: Pause
    Paused --> Playing: Resume
    Playing --> Buffering: Seek
    Paused --> Buffering: Seek
    Playing --> Ended: end of stream
    Ended --> Loading: next track
    Ended --> Idle: queue empty
    Error --> Loading: retry or skip
```

## Components

| Component | Behaviour |
|---|---|
| RangeFetcher | Chunked downloads into a ring buffer with read-ahead, stall detection and refetch, exposes `buffered_ranges` for the seek bar, writes through to the cache. |
| Decoder | FFmpeg with a custom `AVIOContext`. WebM/Opus and MP4/AAC to float32 PCM. swresample to the device rate. |
| Output | miniaudio on WASAPI shared mode, device enumeration and selection, follows default-device changes, optional exclusive mode. |
| Player | Sample-accurate position clock. Seek via WebM Cues or MP4 sidx (range-request the right byte offset). Perceptual volume curve and mute. |
| Gapless + crossfade | Crossfade 0–12s. The next track is pre-resolved and pre-decoded 15s ahead. |
| Loudness | Gain from `loudnessDb` (like YTM's stable volume), with a limiter. |
| RateController | Variable-ratio resampling, ±2%, for Jam drift correction. |
| Jitter buffer | Configurable pre-roll, 2s in Jam mode (doc §10.3). |
| PlaybackReporter | Hits the `playbackTracking` videostats and watchtime URLs so YTM history and recommendations keep learning. |

## Rules

- The audio callback is real-time: no locks, no allocation, no logging. PCM arrives through a lock-free ring buffer; position leaves as an atomic.
- The position clock is the source of truth for lyrics sync and the Jam pulse.
- FFmpeg is an LGPL build with only avformat/avcodec/swresample and the matroska, mov, opus and aac components.

## Tasks (from the plan)

- [ ] 4.1 RangeFetcher (ring buffer, stall refetch, `buffered_ranges`, cache write-through)
- [ ] 4.2 Decoder (AVIO, Opus/AAC, swresample)
- [ ] 4.3 Output (WASAPI shared, device selection, default-device follow, exclusive)
- [ ] 4.4 Player state machine, sample clock, Cues/sidx seek, volume and mute
- [ ] 4.5 Gapless + crossfade
- [ ] 4.6 Loudness normalisation with limiter
- [ ] 4.7 RateController ±2%
- [ ] 4.8 Jitter buffer
- [ ] 4.9 PlaybackReporter
- [ ] 4.10 `ytm-cli play <id…>` with a keyboard UI
- [ ] 4.11 Tests: decoder fixtures, seek within 20ms, gapless gap ≤5ms, RateController convergence

**Exit M4:** the CLI plays a playlist gaplessly, seeks accurately, moves output when headphones are unplugged, and plays show up in YTM history.

## Open questions / to fill in during implementation

- Ring buffer size and read-ahead depth outside Jam mode.
- Stall detection threshold.
- Limiter design (look-ahead or not) and target loudness.
- Resampler choice for RateController (swresample compensation vs. own) and its CPU cost.
- Exact watchtime reporting cadence YTM expects.
