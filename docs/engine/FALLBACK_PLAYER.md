# Fallback player

> **When to read this:** touching the hidden WebView2 fallback backend, its allowlist or controller script, or the shared WebView2 environment used by the login window.

**Status:** Planned (Phase 3)

## When it activates

```mermaid
flowchart TD
    A["Play request"] --> B{"Premium account?"}
    B -- no --> F["FallbackBackend<br/>ads intact"]
    B -- yes --> C{"startup canary OK?"}
    C -- no --> F
    C -- yes --> D{"resolve stream"}
    D -- OK --> N["NativeBackend"]
    D -- "SABR only / BotCheck /<br/>NeedsFallback" --> F
    F --> BAN["non-blocking banner<br/>LogFallback"]
```

## Control path

```mermaid
sequenceDiagram
    autonumber
    participant E as Engine
    participant FB as FallbackBackend
    participant WV as Hidden WebView2<br/>music.youtube.com
    participant CS as Controller script<br/>injected
    E->>FB: Load(videoId)
    FB->>WV: navigate, allowlisted hosts only
    FB->>CS: postMessage load videoId
    CS-->>FB: state event: playing, position
    FB-->>E: PlaybackStateChanged
    E->>FB: Seek(pos)
    FB->>CS: postMessage seek
    Note over E,CS: no rate control: Jam degrades to hard seeks
```

## Design decisions

- **Same interface:** implements `IPlaybackBackend`, so the rest of the engine doesn't care which backend is live.
- **Strict navigation and request allowlist:** `music.youtube.com`, `*.googlevideo.com`, `*.gstatic.com`, `*.google.com`, `*.ggpht.com`, `*.ytimg.com`. Everything else is blocked.
- **Controller script:** `load(videoId)`, play, pause, seek, volume, plus state events through `postMessage`.
- **Limits:** no rate control (Jam runs in hard-seek-only mode, flagged in the UI), no encrypted cache, no loudness or crossfade from our pipeline.
- **Shared environment:** the WebView2 environment is shared with `LoginWindow` (see `AUTH.md`).
- **Free accounts** always use this backend, so YouTube's ads still play (doc §8.1).

## Tasks (from the plan)

- [ ] 3.7 Health canary switches to fallback and shows the banner
- [ ] 3.8.1 Hidden WebView2 with navigation and request allowlist
- [ ] 3.8.2 Injected controller script
- [ ] 3.8.3 `IPlaybackBackend` implementation (no rate control)
- [ ] 3.8.4 Shared WebView2 environment with LoginWindow
- [ ] 10.6.7 Jam hard-seek-only mode with the fallback backend

## Security rules

- Messages from the page are untrusted data: validate every `postMessage` payload against a fixed shape.
- No host objects exposed to the page beyond the minimal message channel.
- New-window requests and downloads are denied.

## Open questions / to fill in during implementation

- Which DOM/player hooks the controller script uses (record from recon), and how we detect when they change.
- How the fallback gets the queue context (load a watch URL with a playlist, or one video at a time).
- Whether the fallback window ever needs to be shown (e.g. a consent or bot-check page).
- Can the native backend be retried automatically after a later canary passes?
