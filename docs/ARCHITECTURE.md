# Architecture

> **When to read this:** first time in the codebase, or before adding a new subsystem or crossing a layer boundary.

## Live data flow (animated)

![Animated architecture flow: commands, stream URLs, audio bytes, cache writes and events](diagrams/architecture-flow.svg)

Blue dots are commands from the UI. They go through `EngineApi` to the InnerTube client and out to YouTube Music. The **stream resolver** hands a playable URL (purple) to the **fetcher**. **Audio bytes** (green) stream from googlevideo, through decode and rate control, out to the speakers, and every chunk is written through to the **encrypted cache** (amber). State changes come back as **events** (pink) on the `EventBus`.

## Layer map

```mermaid
flowchart TB
    subgraph UI["UI adapter (GUI thread)"]
        QT["Qt Quick / QML<br/>(main)"]
        WEB["TS/CSS in WebView2<br/>(ui/web branch)"]
    end

    subgraph ENG["engine/ (C++23, no Qt)"]
        direction TB
        API["EngineApi<br/>commands"] --> CORE
        BUS["EventBus<br/>events"]
        subgraph CORE["Subsystems"]
            direction LR
            AUTH["Auth<br/>DPAPI cookies · SAPISIDHASH"]
            IT["InnerTube<br/>client · parsers · mutations"]
            STR["Stream<br/>cipher · n-param · PoToken"]
            AUD["Audio<br/>fetch → decode → rate → out"]
            LIB["Library<br/>sync · LCM · SearchEngine"]
            Q["Queue / Radio"]
            CACHE["Cache<br/>AES-256-GCM"]
            LYR["Lyrics<br/>YTM timed · LRCLIB"]
            JAM["Jam client<br/>clock sync · drift control"]
            MIG["Migration<br/>Spotify → YTM · two-way sync"]
        end
        PB{{"IPlaybackBackend"}}
        PB --> NAT["NativeBackend"]
        PB -. "fallback only" .-> FB["FallbackBackend<br/>hidden WebView2"]
        CORE --> BUS
    end

    QT & WEB -->|commands| API
    BUS -->|events, marshalled to UI thread| QT & WEB
    IT -->|HTTPS| YTM[(music.youtube.com<br/>InnerTube)]
    AUD -->|ranged HTTPS| GV[(googlevideo.com)]
    LYR -->|HTTPS| LRC[(lrclib.net)]
    JAM -->|WebSocket| JS[(Jam server)]
    MIG -->|"HTTPS (user's own app, PKCE)"| SPA[(api.spotify.com)]
    AUD --> SPK[/"WASAPI device"/]
```

## Threads

```mermaid
flowchart LR
    subgraph GUI["GUI thread"]
        V["QML views + models"]
    end
    subgraph POOL["TaskPool workers (stop_token aware)"]
        W1["HTTP + parsing"]
        W2["library sync"]
        W3["prefetch + cache writes"]
    end
    subgraph RT["Audio thread (miniaudio / WASAPI)"]
        CB["render callback<br/>no locks · no alloc · no logging"]
    end
    V -- "EngineApi call (returns immediately)" --> POOL
    POOL -- "Publish(event) → queued to GUI" --> V
    POOL -- "PCM via lock-free ring buffer" --> CB
    CB -- "atomic position clock" --> V
```

- **One process.** The Qt app links `ytm_engine` directly. There is no Node, no Python and no Electron.
- The **GUI thread** never blocks on I/O. **Workers** do HTTP, parsing, sync and cache writes. The **audio thread** is real-time safe.

## Playing a track (sequence)

```mermaid
sequenceDiagram
    autonumber
    participant UI as Qt UI
    participant API as EngineApi
    participant IT as InnerTube
    participant SR as StreamResolver
    participant AU as Audio pipeline
    participant BUS as EventBus
    UI->>API: Play(videoId, queueContext)
    API->>IT: /next (queue, lyrics + related ids)
    API->>SR: Resolve(videoId)
    SR->>IT: /player (signatureTimestamp, PoToken)
    SR->>SR: decipher sig + n-param in QuickJS
    alt native stream available
        SR-->>AU: audio URL (itag 774/141, Premium)
        AU->>AU: fetch → decode → output (+ cache write)
    else SABR-only / canary failed / free account
        SR-->>API: NeedsFallback
        API->>AU: FallbackBackend.Load(videoId)
    end
    AU->>BUS: PlaybackStateChanged(Playing, position)
    BUS-->>UI: update player bar, lyrics, SMTC
```

## Choosing a playback backend

```mermaid
flowchart TD
    A[Play request] --> B{Premium account?}
    B -- no --> F[FallbackBackend<br/>YouTube's own playback, ads intact]
    B -- yes --> C{Startup canary OK?}
    C -- no --> F
    C -- yes --> D{Resolve stream}
    D -- OK --> N[NativeBackend<br/>256k audio, rate control, cache]
    D -- SABR-only / BotCheck --> F
    D -- Unplayable / region --> U[Show 'Unavailable' and skip<br/>in Jam: mute locally, keep sync]
```

## Key seams

| Seam | Why it exists |
|---|---|
| `IPlaybackBackend` | Native engine and WebView2 fallback are interchangeable (see the decision chart above). |
| `EngineApi` + `EventBus` | Both UIs (Qt and web) drive the same engine. Versioned in `docs/ENGINE_API.md`. |
| `ILyricsProvider` | YTM timed lyrics, then LRCLIB, then plain lyrics, chained by confidence. |
| Platform interfaces | DPAPI, SMTC, WebView2 and the share sheet are Windows-only. Ports swap the implementation. |
| Engine platform files (ADR-0251) | One portable header (UTF-8 `std::string`, `std::filesystem::path`, no Windows types) and one `.cpp` per platform: `engine/Private/Platform/Win/`, `Posix/` (plain POSIX: `openat`/`O_NOFOLLOW`/`renameat`/`fsync`), `Android/` (replaces a Posix file of the same name). `engine/PlatformSources.cmake` lists them; CMake picks by target. |
| Jam `Bus` / `StateStore` (server) | Single-node in-memory (P10), swapped for Redis (P11) without touching business logic. |

## On-disk layout (see `Paths`)

```mermaid
flowchart LR
    subgraph R["%APPDATA%\Unrecorded (roaming, small, durable)"]
        S[settings.json]
        C[cookies.bin · DPAPI]
        M[metadata.json]
        SK[skins/]
        TH[themes/]
    end
    subgraph L["%LOCALAPPDATA%\Unrecorded (local, regenerable)"]
        LG[logs/ytm.log + ytm.N.log]
        AC["cache/audio/*.ytmc · AES-256-GCM"]
        TC[cache/thumbnails/]
        LC[cache/lyrics/]
        PJ[cache/player/ base.js]
    end
```

`YTM_DESKTOP_HOME` overrides both roots (tests and the CLI).

On Android the platform hands the engine its folders (`Paths::InitialiseRoots`, ADR-0251): settings, library and logs in `filesDir` (`files/logs`), secrets (`cookies.bin`, the cache and Jam keys, `Paths::GetNoBackupDir`) and the audio cache with downloads (`no_backup/cache/audio`, `Paths::GetAudioCacheDir`) in `noBackupFilesDir`, regenerable caches in `cacheDir`. On desktop `GetNoBackupDir` is the roaming root and `GetAudioCacheDir` is `cache/audio`, so nothing moves.

## Diagram conventions for all docs

- Use **Mermaid** (flowchart, sequenceDiagram, stateDiagram-v2, classDiagram) for structure and flows. GitHub and JetBrains render it inline.
- Use **animated SVG** (SMIL `animateMotion`, no scripts) in `docs/diagrams/` for anything that moves: data pipelines, sync pulses, network fan-out. Reference it with `![alt](diagrams/x.svg)` and always explain it in the surrounding text, since alt text is what screen readers get.
- Every feature doc should open with at least one diagram of how the feature works.
