# Audio pipeline

> **When to read this:** touching fetching, decoding, output devices, the player state machine, gapless/crossfade, loudness, rate control or playback reporting.

**Status:** Core implemented (Phase 4, branch `phase/04-audio`). Live streaming waits on Phase 3 (stream resolver).

![Animated audio pipeline: compressed bytes flow from googlevideo through the fetcher and ring buffer to the decoder, PCM flows through rate control to WASAPI output, and chunks are written through to the encrypted cache](../diagrams/audio-pipeline.svg)

Green dots are compressed bytes (Opus/AAC) fetched in ranged chunks into a ring buffer with read-ahead. The Media Foundation decoder (ADR-0014; the FFmpeg plan was dropped) reads them through the MP4 validation gate and produces float32 PCM (blue), which passes through the RateController (±2%, used by the Jam) to miniaudio on WASAPI. Every fetched chunk is also written through to the encrypted cache (amber).

## Player state machine

As built: an underrun does not change the state (it is counted, `GetUnderrunCount`), and a seek keeps the state it had.

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Loading: Play
    Loading --> Buffering: stream resolved
    Loading --> Error: resolve failed
    Buffering --> Playing: Play
    Playing --> Paused: Pause
    Paused --> Playing: Resume
    Playing --> Ended: end of stream
    Ended --> Loading: next track
    Ended --> Idle: queue empty
    Error --> Loading: retry or skip
```

## Components

| Component | Behaviour |
|---|---|
| RangeFetcher | Chunked downloads into a ring buffer with read-ahead, stall detection and refetch, exposes `buffered_ranges` for the seek bar, writes through to the cache. |
| Decoder | Media Foundation (ADR-0014, no FFmpeg) behind the MP4 validation gate. MP4/AAC to float32 PCM at the track's rate; the device is opened at that rate. |
| Output | miniaudio on WASAPI shared mode, device enumeration and selection, follows default-device changes, optional exclusive mode. |
| Player | Sample-accurate position clock. Seek via WebM Cues or MP4 sidx (range-request the right byte offset). Perceptual volume curve and mute. |
| Gapless + crossfade | Crossfade 0–12 s, or a gapless sample-accurate start with crossfade 0. The queue's next item is resolved and opened 15 s plus the fade before the end and queued in the Player. Native player only, off during a Jam (ADR-0247, see "Gapless and crossfade" below). |
| Loudness | Gain from `loudnessDb` (like YTM's stable volume), then the output limiter (`PeakLimiter`, -0.1 dBFS, see "Output limiter" below). |
| RateController | Variable-ratio resampling, ±2%, for Jam drift correction. |
| Jitter buffer | Configurable pre-roll, 2s in Jam mode (doc §10.3). |
| PlaybackReporter | Hits the `playbackTracking` videostats and watchtime URLs so YTM history and recommendations keep learning. |

## Rules

- The audio callback is real-time: no locks, no allocation, no logging. PCM arrives through a lock-free ring buffer; position leaves as an atomic.
- The position clock is the source of truth for lyrics sync and the Jam pulse.
- No FFmpeg (ADR-0014): decoding is Media Foundation's in-box MPEG-4 source and AAC decoder, behind our own validation gate.

## Tasks (from the plan)

- [ ] 4.1 RangeFetcher (ring buffer, stall refetch, `buffered_ranges`, cache write-through)
- [ ] 4.2 Decoder (AVIO, Opus/AAC, swresample)
- [ ] 4.3 Output (WASAPI shared, device selection, default-device follow, exclusive)
- [ ] 4.4 Player state machine, sample clock, Cues/sidx seek, volume and mute
- [x] 4.5 Gapless + crossfade (wired to the queue by ADR-0247)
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
- Limiter design (look-ahead or not) and target loudness. *Answered (ADR-0235):* no look-ahead, instant attack, 100 ms release, ceiling -0.1 dBFS; see "Output limiter".
- Resampler choice for RateController (swresample compensation vs. own) and its CPU cost.
- Exact watchtime reporting cadence YTM expects.

## As built (Phase 4)

```mermaid
flowchart LR
    SRC["IByteSource<br/>File | RangeFetcher | (P5) EncryptedCache"] --> DEC["MfDecoder<br/>Media Foundation AAC<br/>(ADR-0014: no FFmpeg)"]
    DEC -->|float PCM| DT["Decode thread<br/>gapless hand-over,<br/>equal-power crossfade"]
    DT -->|lock-free| RING[("SpscRing<br/>2 s jitter buffer")]
    RING --> CB["Audio callback (RT)<br/>VariableRateResampler ±2%,<br/>volume × loudness gain → PeakLimiter"]
    CB --> MA["miniaudio<br/>WASAPI (default follows device changes)"]
    CB -. "media-time clock,<br/>track boundary" .-> POS["Position / TrackChanged"]
```

| Piece | File | Notes |
|---|---|---|
| Byte sources | `Audio/ByteSource.h`, `Audio/RangeFetcher.h` | RangeFetcher: `&range=` chunks ≤10 MB, read-ahead thread, 403/410 → UrlRefresher + 1 retry, chunk observer (cache write-through), buffered ranges for the seek bar. A chunk is fetched by one thread; a waiter stopped while another thread fetches it returns `Cancelled` and leaves that fetch alone (ADR-0235) |
| Decoder | `Platform/Win/MfDecoder.cpp` | Bytes pass the **MP4 validation gate** first (`Audio/Mp4Validator.h`, see below). IStream adapter → `MFCreateMFByteStreamOnStream`, content type `audio/mp4`, in-box MPEG-4 source and AAC decoder only. **Seek = 200 ms pre-roll + trim**: sample-exact and bit-identical to a from-start decode |
| Player | `Audio/Player.h` | States Idle/Loading/Buffering/Playing/Paused/Ended/Error. Cubic volume curve. Media-time clock. Gapless `QueueNext`, crossfade 0–12 s, `SetPlaybackRate` (Jam), `SetTrackLoudnessDb`, output limiter. `PlayerOptions::bManualOutput` opens no device: the owner pulls samples with `RenderAudio` (tests) |
| Ring | `Audio/SpscRing.h` | Lock-free SPSC. Flush performed by the consumer (single mover of the read index) |
| Resampler | `Audio/VariableRateResampler.h` | Cubic Hermite, no allocation in the callback. Transparent at 1.0 until the first rate change; after a Jam correction the phase keeps a fraction, so it interpolates (a slight treble loss) until the next flush (seek or load) |
| Devices | `ListOutputDevices()`, `PlayerOptions::DeviceId`, `Player::SetOutputDevice` (v3) | Unknown id → default device. `SetOutputDevice` reopens the device mid-track with the same format; the ring, decoder and clock are untouched, so playback continues where it was (player bar picker, 7.1.4) |

**Bugs caught by tests during Phase 4** (kept as regression tests):
1. AAC MDCT overlap made the first frame after a seek garbage. Fixed with pre-roll.
2. A RangeFetcher publication race allowed duplicate chunk fetches. It only showed up under repeated runs, which is why the 100-repeat rule for concurrency tests exists.

Try it: `ytm-cli devices`, `ytm-cli play-file song.m4a 0.5`.

## Validation gate in front of Media Foundation (M6-23, ADR-0142)

```mermaid
flowchart LR
    SRC["IByteSource<br/>RangeFetcher | EncryptedCache | File<br/>(attacker-influenced bytes)"] --> GATE
    subgraph GATE["Mp4ValidatingSource (our code, bounds-checked)"]
        direction TB
        TOP["Top-level walk<br/>ftyp first, known boxes only,<br/>sizes ≤ parent and file, no size 0,<br/>64-bit sizes only on mdat/free/skip"] --> MOOV
        MOOV["moov (≤ 4 MiB, ≤ 4096 boxes, depth ≤ 10)<br/>exactly one 'soun' trak<br/>mp4a + esds: OTI 0x40, AOT 2 or 5,<br/>1–2 channels, 8–96 kHz<br/>table counts fit their boxes"] --> SIDX
        SIDX["sidx: flat, segments inside the file"] --> LAZY
        LAZY["each fragment on first read:<br/>moof ≤ 1 MiB, our track_ID,<br/>trun fits, samples ≤ 16 KiB,<br/>data inside the following mdat"]
    end
    GATE -->|"rejected: DecodeError<br/>(sticky; player falls back)"| FB["fallback / skip"]
    GATE --> MASK["Mask: edts, udta, meta, iods, uuid<br/>shown as 'free'"]
    MASK --> MF["In-box MPEG-4 source<br/>(mfmp4srcsnk.dll via DllGetClassObject)"]
    MF --> CHECK{"1 stream,<br/>native subtype AAC?"}
    CHECK -- no --> FB
    CHECK -- yes --> DEC["In-box AAC decoder MFT<br/>(MSAudDecMFT.dll, local registration,<br/>module verified)<br/>no DXVA, no converters"]
    DEC -->|float PCM| OUT["MfDecoder → Player"]
```

The bytes the decoder parses come from googlevideo or the cache, so they are hostile input to a system parser that runs in our process (the one holding the session). Rather than move decoding out of process (evaluated and rejected in ADR-0142), the engine narrows what Media Foundation ever sees:

- **Structure.** `Mp4ValidatingSource::Open` walks the top level and parses the whole `moov` strictly: children must tile their parent exactly, there is a box budget, a depth cap and size caps, and every sample table's entry count must fit its box (`stts`/`stsc`/`stsz`/`stco`/`co64`/`ctts`/`stss`). Non-fragmented files also have every chunk checked to lie inside an `mdat`, with `stsc` × `stsz` accounting for every sample. Unknown boxes are refused, except metadata, which is size-bounded, never parsed and then hidden.
- **Codec whitelist.** Only `mp4a` (version 0) whose `esds` says objectTypeIndication 0x40 (MPEG-4 audio) and audioObjectType 2 (AAC-LC, itags 140/141) or 5 over an LC core (HE-AAC v1, itag 139, the "low" quality), mono or stereo. `Opus`, `ac-3`, `enca`, MP3-in-mp4a (0x6B), AAC Main/LTP/SSR, HE-AAC v2 (29) and more than two channels are all refused.
- **Fragments, lazily.** A `sidx` splits the rest of the file into segments. The first read that reaches a segment validates its `moof` (one `traf` for our track, `trun` sample counts and sizes, data offsets inside the following `mdat`) before passing any byte through. Track start and seeks cost no extra network: the gate reads only bytes Media Foundation is about to read anyway (`Mp4Validator.OpenReadsOnlyTheHeaderAndFragmentsAreCheckedWhenReached`). Without a `sidx`, all fragments are checked at open.
- **Media Foundation surface.** The MPEG-4 source and the AAC decoder come straight from their System32 DLLs (`LoadLibraryExW(LOAD_LIBRARY_SEARCH_SYSTEM32)` + `DllGetClassObject`), not through the source resolver, the COM registry or MFT enumeration. Third-party codec packs, per-user CLSID overrides and content sniffing are all out of the path. The source reader runs with `MF_SOURCE_READER_DISABLE_DXVA` and `MF_READWRITE_DISABLE_CONVERTERS`, and without hardware transforms. Before decoding, the engine checks that the source exposes exactly one stream, that its native type is raw AAC with at most two channels, and that the decoder the reader built lives in `MSAudDecMFT.dll`.
- **Failure.** Every rule returns `ErrorCode::DecodeError` ("MP4 rejected: <rule>") and logs one `LogAudio` warning with the rule only, never a URL. A rejection during playback is sticky: every later read fails, Media Foundation stops cleanly, and the backend policy retries the track on the fallback player.

Tests: `tests/engine/Audio/Mp4ValidatorTests.cpp` builds every malformed file in-test (oversized and parent-overflowing boxes, size 0/1 abuse, depth and box-count bombs, sample tables and `trun`s larger than their boxes, two tracks, a video track, Opus/AC-3/MP3/AAC Main/HE-AAC v2, 0/6 channels, `mfra`, hierarchical `sidx`, truncations). It also repackages real Media Foundation-encoded AAC frames into a YouTube-shaped stream (`sidx` + fragments + edit list) that must decode and seek through the whole hardened path.

### Android: our own sample reader into AMediaCodec (14.1.5, ADR-0256)

On Android no platform parser sees the container. `CreatePlatformDecoder` (`Platform/Android/AudioDecoder.cpp`, `AndroidAacDecoder`) puts the same validation gate in front, then `Mp4SampleReader` (`Audio/Mp4SampleReader.h`, portable) hands single raw AAC frames and the `esds` AudioSpecificConfig (`csd-0`) to `AMediaCodec` ("audio/mp4a-latm", `is-adts` 0). The codec runs in Android's sandboxed media codec process; `AMediaExtractor` is never used.

- **Reader.** It covers the subset the gate accepts: one `soun` track, `mp4a`/`esds` with AAC-LC or HE-AAC v1, mono or stereo, either fragmented (`mvex`, an optional `sidx`, then `moof`/`mdat` pairs, one fragment in memory at a time) or classic (`stts`/`stsc`/`stsz`/`stco`/`co64`, all samples in memory, at most 2^19). It stands on its own, without relying on the gate: box nesting is fixed in code (no recursion on box contents), children must tile their parent, top-level boxes are read whole only below the `Mp4Limits` caps (`moov` 4 MiB, `moof` and `sidx` 1 MiB), a 64-bit size is taken only for `mdat`/`free`/`skip`, size 0 is refused, box counts and table entries are capped, every sample must lie inside its `mdat` (and be 1 B to 16 KiB with a non-zero duration), fragment sample counts are capped at 65,536, and media times above 2^62 are refused, so no sum can wrap. Errors are `DecodeError` ("MP4 reader: <rule>"); after one, `Next()` stays failed until a `Seek()`.
- **Seeks.** With a `sidx`, a seek jumps to the segment whose time is at or before the target (stepping back at most four segments if the `tfdt` times disagree), then walks forward through fragment headers. Without one it walks the headers from the first fragment. A seek never reads payload bytes (`Mp4SampleReader.ASeekReadsNoPayloadOfEarlierFragments`). The decoder starts 200 ms early, flushes the codec and drops output up to the target by presentation time, as MfDecoder does; the edit list's priming is dropped the same way at the start.
- **Output.** The codec is asked for float PCM (`pcm-encoding` 4). If it gives 16-bit, the decoder converts. `Prime()` decodes until the output format is known, so `GetFormat()` is final. A format change mid-track is a `DecodeError`.

Tests: `tests/engine/Audio/Mp4SampleReaderTests.cpp` runs on every desktop build. It covers valid files (indexed, unindexed, through the gate, non-fragmented, edit list, HE-AAC and mono, padding between fragments), seeks (sidx, header walk, tables, past the end, recovery after a failure, and a recording source proving no earlier payload is read), and malformed input: every truncation point, box sizes 0/1/4/7/huge on every header box, 64-bit sizes, `sidx` offsets and sizes out of range or mid-fragment, `trun`s past their `mdat`, zero durations and sizes, huge `tfdt`, broken sample tables, box floods (300,000 top-level boxes, 5,000 children) and a 100,000-deep nesting bomb. A deterministic mutation loop runs 4,500 mutated files (fixed seeds) through the reader, its seeks, and the gate plus reader. `ytm_fuzz_mp4` is the libFuzzer target for the same entry point. On the device, `tests/android/AacDecoderDeviceCheck.cpp` encodes a stereo sine with the platform AAC encoder, wraps it with the same builder and checks format, priming, both tones, sample-accurate seeks, the end of the stream and malformed input (docs/TESTING.md).

## Gapless and crossfade (4.5, ADR-0247)

**How the next song is picked.** The next song is the queue's next item, exactly what `QueueModel::PeekNext` returns and what a track ending the ordinary way would play. There is no separate rule for transitions:

| Queue state | Next song |
|---|---|
| Repeat One | The same item again (a new play, counted again) |
| Shuffle on | The item after the current one in the queue as shown: shuffle reorders the items themselves, so "next" is never re-drawn at random |
| Repeat All, last item | The first item |
| Repeat Off, last item | Nothing: the track ends normally and playback stops |
| "Play next" / queue edits | Whatever sits after the current item when the preload starts; an edit later re-targets it (below) |

Radio and autoplay don't extend the queue at its end (`QueueModel::NeedsMore` / `AppendRadio` have no caller): a radio arrives as a full list, so the last song of a radio queue is followed by nothing, as before.

```mermaid
sequenceDiagram
    participant W as Controller worker
    participant P as Preload thread
    participant N as NativeBackend / Player
    W->>W: Tick (1 s): PlanTransition
    Note over W: Preload once 15 s + fade are left
    W->>P: job (videoId, cached?)
    P->>P: cache open or stream resolve + open decoder
    P-->>W: PreparedTrack (or an error)
    W->>N: QueueNext (decoder + loudness)
    N->>N: decode thread mixes the tail and the head<br/>(equal power) or appends gaplessly
    N-->>W: TrackChanged (callback crossed the boundary)
    W->>W: close old play at the hand-over position,<br/>AdoptNext, Queue.AdvanceTo, open new play
```

`PlanTransition` (`Playback/TrackTransition.h`, pure, tested case by case) decides at the end of every load and on every tick, in this order:

| Reason | No preload when |
|---|---|
| `Disabled` | Gapless is off and crossfade is 0 |
| `JamActive` | Auto-advance is off (a Jam: the room decides what plays and when, for everyone at once) |
| `NotNative` | The current track plays on the WebView2 fallback, which can't mix two tracks |
| `NothingNext` | `PeekNext` is empty |
| `NextNotNative` | The next track isn't cached and would stream on the fallback (fallback backend choice, or offline) |
| `UnknownDuration` | The current track's length isn't known yet |
| `TooEarly` | More than `PreloadLead` = 15 s + the fade is left |
| `Preload` | Otherwise: resolve and open the next track now |

The preload runs on its own thread (a stream resolve can take seconds and must not hold up the worker). A cached track opens from the encrypted cache with its stored loudness and fetches its `playbackTracking`; a streamed one goes through `NativeBackend::PrepareNext`, the same resolve as a normal load. The prepared decoder is handed to `Player::QueueNext` with its loudness.

**In the Player.** The decode thread starts the fade `Crossfade::EffectiveFrames` before the current track's end: the set length, but at most half of the current track and half of the next one. The two are mixed with the equal-power curve (`out = cos(p·π/2)`, `in = sin(p·π/2)`, so `out² + in² = 1`). With crossfade 0 and gapless on, the next track's first frame follows the current one's last frame in the ring, with no gap and no overlap. The loudness gain switches at the boundary (the old track's samples are scaled by `old gain / new gain` while they mix), so each track keeps its own level. A `PendingBoundary` marks the ring frame where the new track starts; when the callback crosses it, it stores the old track's final position (`GetHandOverPosition`), switches the gain and restarts the clock at 0, using only atomics, and sets `TrackChanged`. That is the moment the app switches: the now-playing info, the snapshot and the plays all change when the new track is first heard, not when the fade is decoded 2 s earlier.

**Counted once.** At the switch the controller closes the old play as `Completed` at the hand-over position (its report ends there) and opens a new play for the new item, with no `Loading` state and no `Ended` in between. History, stats and YouTube's watchtime each see one play per track. The overlap is counted for both tracks, as the media time each actually rendered.

**Edge cases**

| What happens | Result |
|---|---|
| The next track can't be resolved or opened | Logged at Info, not retried. The current track ends and the next loads the ordinary way (and is skipped there if it really can't play) |
| Skip, previous, play an item, or a new load during the fade | The new request wins: `Load` drops the queued track and the fade, and a `TrackChanged` that arrives late is ignored (load generation) |
| Seek before the fade is heard | Seeks the current track. The queued track stays and the fade happens again near the new end |
| Seek after the new track is heard | Seeks the new track. The rest of the old track's tail is dropped |
| Pause during the fade | Both tracks freeze where they are; play continues the fade |
| Queue edited, repeat or shuffle changed, before the fade starts | The next tick (at most 1 s) sees a different next item and replaces the queued one |
| Queue edited after the fade started | The fade finishes. If the item moved, the queue jumps to wherever it is now. If it was removed, the controller switches the ordinary way to the queue's next item |
| Track shorter than 2 × the fade | The fade is capped at half the shorter track. A track shorter than the lead time preloads its successor as soon as it starts |
| Current or next track on the fallback player | A clean switch with a short gap, no fade. Settings says so |
| Jam | Off: a Jam turning on drops a queued track. Every listener changes song when the room says so, which a local crossfade would break. Settings says so |
| Settings changed | Applies from the next transition. A fade that has started finishes |

**Real-time rule kept.** The callback still only reads and writes atomics: the boundary, the hand-over position and the pending gain are atomics set by the decode thread, and the decoders are swapped on the decode thread under its control mutex, never in the callback.

Tests: `TrackTransitionTests.cpp` (the curve, the half-track cap, each plan reason, the lead time, next-song selection with repeat, shuffle, the end of the queue and play next, `AdvanceTo` after edits), `PlayerTests.cpp` (fade cap and curve on real samples, replace and cancel until the fade starts, seek before and after the fade is heard, pause mid-fade, per-track loudness) and `PlaybackControllerTests.cpp` (no load and one play per track at a gapless switch, no preload during a Jam, on the fallback or at the end, resolve failure, queue edits before and after the fade, a removed track, Repeat One, a skip racing the switch).

## Output limiter (4.6, ADR-0235)

```mermaid
flowchart LR
    R["Resampler output<br/>(post-mix PCM)"] --> TAP["AudioTap<br/>(visualizer, pre-gain)"]
    R --> G["× volume (cubic)<br/>× loudness gain<br/>(-20 .. +6 dB)"]
    G --> P{"frame peak<br/>over -0.1 dBFS?"}
    P -- "yes" --> A["attack: gain drops at once<br/>to ceiling / peak<br/>(same gain on every channel)"]
    P -- "no" --> REL["release: gain recovers<br/>toward 1 (100 ms)"]
    A & REL --> OUT["device<br/>(never a sample ≥ 1.0)"]
```

Loudness normalisation boosts a quiet-rated track by up to +6 dB, so a peak at -3 dBFS would reach +3 dBFS and clip in the device. Until 2026-12-09 nothing stopped it: the callback multiplied by the gain and handed the result to WASAPI. `PeakLimiter` (`Audio/PeakLimiter.h`) now sits after the gain:

| Choice | Value | Why |
|---|---|---|
| Ceiling | -0.1 dBFS (0.98855) | Just under full scale, so a sample of 1.0 or more never reaches the device. Low enough to catch a boost or a decoder overshoot; high enough that an unboosted track at full volume (YouTube masters at or under 0 dBFS) is almost never touched |
| Attack | Instant | With no look-ahead, only an instant attack guarantees that the frame that would pass the ceiling is already under it |
| Release | 100 ms, exponential | Slow enough not to modulate a single waveform cycle (which is what makes a hard clip sound harsh), fast enough that a lone peak doesn't duck the following bars |
| Linking | One gain per frame for all channels | The stereo image holds; a per-channel clip would shift it |
| Look-ahead | None | A delay line would shift what is audible against the sample clock, which lyrics and the Jam read. The cost is that the attack is a gain step rather than a ramp; at the +6 dB maximum boost it is a ≤ 6 dB step on a peak, far less audible than clipping |

Under the ceiling the output is bit-identical to the plain gain multiply. A NaN or Inf sample becomes silence before peak detection and a non-finite gain mutes the block, so the device never gets a non-finite value; the Player's setters and the `loudnessDb` parser reject non-finite or implausible input too (R-06, R-07 in SECURITY.md). The limiter keeps three floats of state, is prepared in `Load` before the device starts and reset on every seek flush; in the callback it does not allocate, lock or log. Tests: `PeakLimiter.*` (transparent under the ceiling, never over it with +6 dB on a 0.9 sine, the stereo ratio held, not a hard clip, recovery and reset, silence, mono, zero gain) and `Player.LoudnessBoostIsLimitedBelowFullScaleWithoutClippingTheWaveform`, which pulls the Player's real output (`bManualOutput`) for a +0.9/-0.7 square wave boosted +6 dB (1.8 peaks before the fix).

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

`Player::IsExclusive()` reports what was actually opened. Exclusive streams don't follow default-device changes, the trade-off for bypassing the Windows mixer. The output is bit-exact only when the device runs at the track's format and volume x loudness gain is 1; otherwise miniaudio converts it to the device format. It is ignored on the null backend. Verified on the dev machine: the device opened exclusive (`Player.LIVE_ExclusiveModeOpensOrFallsBackToShared`).


## Audio tap for the visualizer (UI polish 2026-11-27, ADR-0160)

![Animated: the audio callback copies post-mix PCM, before volume, into an overwriting ring; once per display frame the UI tick copies the newest window out, our FFT turns it into 32 smoothed bands, and the shader draws them](../diagrams/audio-tap.svg)

```mermaid
sequenceDiagram
    participant CB as Audio callback (real time)
    participant TAP as AudioTap (lock-free ring)
    participant UI as UI tick (FrameAnimation)
    participant E as Engine::GetAudioSpectrum
    participant SA as SpectrumAnalyzer
    Note over CB: resampler output = post-mix PCM
    alt tap enabled (a visualizer is on screen)
        CB->>TAP: Push(block): Claimed = W + n, write mono samples, Written = W + n
    else tap off (default, minimised, hidden, setting off)
        CB-->>CB: one relaxed load, nothing copied
    end
    CB->>CB: × volume × loudness gain → PeakLimiter → device
    UI->>E: once per frame
    E->>TAP: ReadLatest(2048): copy, then check Claimed
    alt no new samples (paused, fallback, idle)
        E->>SA: Decay(dt): ease to 0, bLive = false
    else overrun (the copy was lapped)
        E->>SA: hold the last frame
    else fresh window
        E->>SA: Analyze: Hann → Fft 2048 → 32 bands, RMS, peak, beat → smoothing
    end
    SA-->>UI: AudioSpectrum (0..1 values, bLive, bPcmAvailable)
```

The visualizer background (`docs/ui/QT_UI.md` "Visualizer background") needs the music as numbers, every frame, at no cost to playback:

| Piece | File | Behaviour |
|---|---|---|
| `AudioTap` | `Audio/AudioTap.h` | 8192-sample mono ring, **overwriting**: one producer (the audio callback), no back-pressure. Elements are relaxed `std::atomic<float>`. The producer stores `Claimed` before writing and `Written` after (a seqlock), so `ReadLatest(n)` can tell afterwards whether any slot it copied was overwritten and report the overrun instead of returning torn data. Gated by `SetEnabled`: off, the callback pays one relaxed atomic load. |
| Where it taps | `Player::RenderAudio` | After the resampler (so crossfades are already mixed and the ±2% Jam rate is applied), **before** volume and loudness gain: the bars don't shrink with the volume slider and still move when muted. Downmixed to mono (channel mean). |
| `Fft` | `Audio/Fft.h` | Our own iterative radix-2 complex FFT (no new dependency, ADR-0160): bit-reversal table and twiddles precomputed, no allocation or trigonometry per call. |
| `SpectrumAnalyzer` | `Audio/SpectrumAnalyzer.h` | Hann window, 2048-point FFT (21.5 Hz per bin at 44.1 kHz), 32 log-spaced bands from 40 Hz to 16 kHz (the loudest bin per band; bands narrower than a bin interpolate at their centre), dB with a +3 dB/octave tilt mapped -70..-6 dB → 0..1. RMS (60 dB scale) and peak from the newest 1024 samples. Beat: the bass bands (≤ 160 Hz) rising 0.1 above their 120 ms average, at most every 280 ms, then decaying over 180 ms. Every value has one-pole smoothing (attack 25 ms, release 250 ms) scaled by the real frame interval, so 60 and 144 Hz displays match. |
| API | `Engine::SetAudioSpectrumEnabled(bool)`, `Engine::GetAudioSpectrum(AudioSpectrum&)` (v12) | Runs on the caller's thread (the UI tick), never the audio thread. An `atomic_flag` guard lets one caller at a time run the analyzer; a concurrent caller copies the last published frame, under a mutex held only for that copy (ADR-0234), and never reads the analyzer mid-update. `bPcmAvailable` is false on the WebView2 fallback, which has no PCM: the UI shows an idle animation instead. |

**Rules kept:** nothing on the audio thread allocates, locks, logs or waits for the reader; a reader that falls behind only loses old samples. Coming back from silence (pause, tap just enabled), samples older than the new ones are zeroed so a stale spectrum never flashes for a frame.

Tests (`tests/engine/Audio/VisualizerTapTests.cpp`): the FFT against a naive DFT and on bin-exact sines and an impulse; a sine at each band's centre lights that band at 44.1 and 48 kHz; RMS/peak levels in dB; attack faster than release, no overshoot, frame-rate independent smoothing; a bass onset beats, a held bass note and a treble onset don't; ring wraparound, short reads, pushes larger than the ring, downmix; a concurrent producer at full speed never yields an accepted torn read (20 repeats); the Player feeds the tap only while enabled, at the track's rate, with the volume at 0; the engine returns silence and not-live with nothing playing.

Try it: `ytm-cli play-file song.m4a 0 --spectrum` (muted, the bands still move: the tap is before the volume) or `ytm-cli play --native --spectrum <videoId>`. Verified 2026-11-27 with a signed-out native stream (the first minute, ADR-0017): the 32 bands follow the music, RMS around 0.7.
