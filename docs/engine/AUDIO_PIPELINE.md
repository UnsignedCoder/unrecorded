# Audio pipeline

> **When to read this:** touching fetching, decoding, output devices, the player state machine, gapless/crossfade, loudness, rate control or playback reporting.

**Status:** Core implemented (Phase 4, branch `phase/04-audio`). Live streaming waits on Phase 3 (stream resolver).

![Animated audio pipeline: compressed bytes flow from googlevideo through the fetcher and ring buffer to the decoder, PCM flows through rate control to WASAPI output, and chunks are written through to the encrypted cache](../diagrams/audio-pipeline.svg)

Green dots are compressed bytes (Opus/AAC) fetched in ranged chunks into a ring buffer with read-ahead. The FFmpeg decoder reads them through a custom `AVIOContext` and produces float32 PCM (blue), which passes through the RateController (Â±2%, used by the Jam) to miniaudio on WASAPI. Every fetched chunk is also written through to the encrypted cache (amber).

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
| RateController | Variable-ratio resampling, Â±2%, for Jam drift correction. |
| Jitter buffer | Configurable pre-roll, 2s in Jam mode (doc Â§10.3). |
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
- [ ] 4.7 RateController Â±2%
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

## As built (Phase 4)

```mermaid
flowchart LR
    SRC["IByteSource<br/>File | RangeFetcher | (P5) EncryptedCache"] --> DEC["MfDecoder<br/>Media Foundation AAC<br/>(ADR-0014: no FFmpeg)"]
    DEC -->|float PCM| DT["Decode thread<br/>gapless hand-over,<br/>equal-power crossfade"]
    DT -->|lock-free| RING[("SpscRing<br/>2 s jitter buffer")]
    RING --> CB["Audio callback (RT)<br/>VariableRateResampler ±2%,<br/>volume × loudness gain"]
    CB --> MA["miniaudio<br/>WASAPI (default follows device changes)"]
    CB -. "media-time clock,<br/>track boundary" .-> POS["Position / TrackChanged"]
```

| Piece | File | Notes |
|---|---|---|
| Byte sources | `Audio/ByteSource.h`, `Audio/RangeFetcher.h` | RangeFetcher: `&range=` chunks ≤10 MB, read-ahead thread, 403/410 → UrlRefresher + 1 retry, chunk observer (cache write-through), buffered ranges for the seek bar |
| Decoder | `Platform/Win/MfDecoder.cpp` | IStream adapter → `MFCreateMFByteStreamOnStream`, content type `audio/mp4` (no sniffing). **Seek = 200 ms pre-roll + trim**: sample-exact and bit-identical to a from-start decode |
| Player | `Audio/Player.h` | States Idle/Loading/Buffering/Playing/Paused/Ended/Error. Cubic volume curve. Media-time clock. Gapless `QueueNext`, crossfade 0–12 s, `SetPlaybackRate` (Jam), `SetTrackLoudnessDb` |
| Ring | `Audio/SpscRing.h` | Lock-free SPSC. Flush performed by the consumer (single mover of the read index) |
| Resampler | `Audio/VariableRateResampler.h` | Cubic Hermite, no allocation in the callback, transparent at 1.0 |
| Devices | `ListOutputDevices()`, `PlayerOptions::DeviceId`, `Player::SetOutputDevice` (v3) | Unknown id → default device. `SetOutputDevice` reopens the device mid-track with the same format; the ring, decoder and clock are untouched, so playback continues where it was (player bar picker, 7.1.4) |

**Bugs caught by tests during Phase 4** (kept as regression tests):
1. AAC MDCT overlap made the first frame after a seek garbage. Fixed with pre-roll.
2. A RangeFetcher publication race allowed duplicate chunk fetches. It only showed up under repeated runs, which is why the 100-repeat rule for concurrency tests exists.

Try it: `ytm-cli devices`, `ytm-cli play-file song.m4a 0.5`.

## Playback reporting (4.9, 2026-11-26)

```mermaid
sequenceDiagram
    participant C as Controller / ytm-cli play
    participant R as PlaybackReporter (worker thread)
    participant I as InnerTubeClient.SendStatsPing
    participant Y as s.youtube.com/api/stats
    C->>R: Begin(tracking, length)
    R->>I: playback ping (ver=2, cpn, cmt=0)
    I->>Y: GET + cookies (signed in only)
    loop about 1 Hz
        C->>R: Update(position, playing)
    end
    R->>I: watchtime st/et after 10 s, then every 40 s, and on pause/seek/End
```

- **cpn:** 16 characters from BCryptGenRandom, new for every play.
- **Segments:** a jump of more than 3 s, or backwards, is a seek. It closes the segment where audio was last heard and starts a new one at the target, so skipped audio is never reported as watched.
- **Safety:** the URLs come from `/player`, which is untrusted, and the ping carries the session. `IsAllowedStatsUrl` admits only `https://{s,music,www}.youtube.com/api/stats/...` with no `\`, `@`, whitespace, CR/LF or `#`. Pings are rate-limited like every InnerTube call, never retried (a duplicate would double-count) and never sent when signed out.
- **Native only:** on the fallback, YouTube's own player reports for itself.
- **Cached plays:** a play from the encrypted cache resolved no stream, so it has no stats URLs. When online and signed in, the controller makes one tracking-only `/player` call (`StreamResolver::FetchTracking`: no formats, no cipher work, rate-limited) after playback has started, and reports the play like any other. Offline plays go unreported; YouTube has no offline-play upload we could replay later.

## Exclusive mode (4.3.4)

```mermaid
flowchart LR
    O[PlayerOptions.bExclusive] --> X{"ma_device_init<br/>shareMode = exclusive"}
    X -- OK --> E["exclusive: bypasses the Windows mixer,<br/>other apps silent"]
    X -- refused --> S["shared mode + warning log"]
```

`Player::IsExclusive()` reports what was actually opened. Exclusive streams don't follow default-device changes, which is the trade-off for bit-exact output. It is ignored on the null backend. Verified on the dev machine: the device opened exclusive (`Player.LIVE_ExclusiveModeOpensOrFallsBackToShared`).

