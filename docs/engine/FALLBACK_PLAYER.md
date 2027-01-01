# Fallback player

> **When to read this:** touching the hidden WebView2 fallback backend, its allowlists or controller script, the backend-choice policy, or the WebView2 profile shared with the login window.

**Status:** Implemented (3.7 policy, 3.8.1 to 3.8.4), 2026-11-26. Live-verified: plays, seeks and pauses `dQw4w9WgXcQ` (muted), and `ytm-cli play` chooses it when signed out, including a YouTube ad flagged as such.

## When it activates (`ChooseBackend`, `ShouldRetryOnFallback`)

```mermaid
flowchart TD
    A["Startup"] --> S{"signed in?"}
    S -- no --> F["FallbackBackend<br/>(expected, no banner)"]
    S -- yes --> B{"Premium?"}
    B -- "no (free)" --> F
    B -- "yes / unknown" --> C{"RunStreamCanary<br/>head + deep range"}
    C -- fails --> FB["FallbackBackend + banner"]
    C -- OK --> N["NativeBackend"]
    N -- "track: NeedsFallback / BotCheck /<br/>Forbidden / Unplayable / DecodeError" --> R["retry that track on the fallback"]
    N -- "RegionRestricted / NotFound" --> X["report: YouTube's player would fail too"]
```

Free accounts never go native (doc §8.1: their ads must play). Signed out, native streams are cut off after about a minute anyway (ADR-0017).

## Control path

```mermaid
sequenceDiagram
    autonumber
    participant E as Engine (any thread)
    participant FB as FallbackBackend
    participant UI as Fallback UI thread<br/>(STA + message loop)
    participant WV as Hidden WebView2<br/>music.youtube.com
    participant CS as Controller script
    E->>FB: Load(videoId)
    FB->>UI: queued command (PostMessage)
    UI->>WV: Navigate watch?v=id
    WV->>CS: document created, script injected
    CS-->>UI: {"type":"state",...} via postMessage
    UI->>UI: ParsePageMessage (fixed shape) + source check
    UI-->>E: state callback, atomic snapshot
    E->>FB: Seek(60 s)
    FB->>UI: queued
    UI->>CS: {"cmd":"seek","ms":60000}
```

Public methods never block on the page. They queue a command for the UI thread and read an atomic snapshot (state, position, duration, ad flag).

## Lockdown

| Layer | Rule |
|---|---|
| Top-level navigation | https `music.youtube.com`, `consent.youtube.com`, `accounts.google.com`, or `about:blank`. Everything else is cancelled and logged by host |
| Sub-frames | must pass the request allowlist |
| Runtime version | `WebView2Runtime::CheckInstalled()` before the environment is created: below `157.0.4341.46` (CVE-2026-125350 fix) or with no runtime, `Start()` returns `WebViewOutdated` and no WebView2 starts (ADR-0022) |
| Every request (`WebResourceRequested`, all contexts **and all source kinds**: documents, service workers, shared workers, via `ICoreWebView2_22`; the plain filter, which workers bypass, is only a logged fallback) | https and a host under `youtube.com`, `googlevideo.com`, `ytimg.com`, `ggpht.com`, `googleusercontent.com`, `gstatic.com`, `google.com`, `googleapis.com` (BotGuard/PoToken), `doubleclick.net`, `googleadservices.com`, `googlesyndication.com`, or a Google country domain (`google.com.ng`, `google.de`). Others get a synthetic 403 and the host is logged once. Analytics such as `googletagmanager.com` stay blocked |
| Inbound channel | only web messages whose source is `https://music.youtube.com/...`, each validated by `ParsePageMessage`: exactly six keys, a known state, integer ms within 0 to 24 h, a boolean ad flag, an 11-character id or empty. Anything else is dropped and logged |
| Outbound | a fixed command set (`play`, `pause`, `seek`, `volume`) built by the engine. The script range-checks arguments again |
| Denied | new windows, downloads, every permission (mic, camera, notifications…), script dialogs, context menus, browser accelerator keys, password and autofill saving |
| Off | DevTools, host objects |
| Logging | hosts only, never full URLs (query strings can carry tokens) |

Ad hosts are allowed on purpose: blocking them would make this an ad blocker for free accounts, which the product promises not to be (ADR-0008: the app "does not strip advertisements", and non-Premium accounts get YouTube's own ad-supported playback here). The reason is that promise, not a known playback failure: nothing has shown that a track won't start with them blocked. They are not narrowed to subdomains or paths because no authoritative list of the hosts a YouTube Music ad uses exists, and a guessed list would quietly drop part of an ad's measurement. The hosts are Google's, the same party that already holds the account cookies, so a free user sends them what the website would. Reviewed in ADR-0246.

## Controller script

Injected with `AddScriptToExecuteOnDocumentCreated`. It runs only in the top-level `music.youtube.com` document.
- It observes `document`, not `documentElement`, because `<html>` doesn't exist yet when the script runs. Observing `documentElement` was the first bug found live: the script died silently.
- It attaches to the `<video>` element and reports state on media events, and on `timeupdate` at most every 500 ms.
- It reports the `v=` of the page. When YouTube Music autoplays its own next track, the engine sees a different id, treats its track as ended and pauses the page. After `ended`, the script also holds the element paused.
- The ad flag comes from `.ad-showing` / `.ad-interrupting`.
- It never uses `eval` or `innerHTML` (checked by a unit test).

The first page event after a Load reconciles the page with the engine: play or pause follows the last Play/Pause call, since the page may autoplay on its own.

### Volume and mute hold against the page (1.0.1, ADR-0231)

YouTube Music's own player sets `video.volume` and `video.muted` by itself: on a new media element, around ads, on resume after a pause. In 1.0.0 the engine sent the volume once per Load, so a muted fallback turned itself back on after a few minutes. Now three layers hold it:

```mermaid
sequenceDiagram
    participant App as PlaybackController
    participant FB as FallbackBackend (PageSync)
    participant WV as WebView2
    participant JS as Controller script
    participant P as YouTube's player
    App->>FB: SetVolume(0) (mute)
    FB->>WV: put_IsMuted(TRUE)
    FB->>JS: {"cmd":"volume","value":0}
    JS->>P: video.volume = 0, video.muted = true
    P-->>JS: resets video.volume = 1 (resume, ad)
    JS->>P: volumechange: re-apply (max 20 per second)
    JS-->>FB: state event (paused, playing, ad flag)
    FB->>JS: state or ad flag changed: re-send the volume
```

1. **Host mute.** A wanted volume of 0 also mutes the WebView2 itself (`ICoreWebView2_8::put_IsMuted`), which no script in the page can undo.
2. **The script holds the wanted value.** It keeps the last `volume` command (also before a `<video>` exists) and re-applies it on `volumechange` and on every media event it reports, at most 20 corrections a second so a page that keeps fighting can't spin the loop. Volume 0 also sets `muted`.
3. **The engine re-sends.** `FallbackProtocol::PageSync` (pure, unit-tested) re-sends the volume on every change of the page's state or ad flag, not on the 500 ms position ticks.

## Consent

A fresh profile is redirected to `consent.youtube.com`, which a hidden window can't answer. Measured: the first live run sat there forever.
- At startup, if no `SOCS` cookie exists, store **reject all** (`SOCS=CAI`), the same choice the engine's API calls send and the most privacy-preserving one. `CONSENT=PENDING+…` is what the consent page sets while unanswered, so it doesn't count as a choice.
- If a navigation still heads to the consent page, cancel it, store reject-all and retry the track once per Load.

## Shared profile (3.8.4)

The fallback uses the login window's profile folder (`<local>/webview2-login`), so it plays with the session the user signed in with. WebView2 refuses to open one profile twice with different options, so both build their environment from `WebView2Shared::MakeOptions()`. The only relaxed setting is autoplay without a user gesture, because the hidden window is never clicked.

The profile is **not** split into an ephemeral fallback profile: the fallback exists to play as the signed-in user (free accounts, native breakage), and a separate profile would play signed out (ADR-0021). Instead, sign-out tears the fallback down: `Engine::SignOut` blocks `GetFallback`, calls `PlaybackController::DetachFallback()` (stops it if active, removes its state callback), destroys the `FallbackBackend` (its STA thread joins), then `DeleteLoginProfile` clears and deletes the folder (docs/engine/AUTH.md, Sign-out). The next signed-out play creates a fresh fallback on an empty profile.

## Limits

- No rate control: `SupportsRateControl()` is false, so the Jam runs hard-seek-only on this backend (10.6.7).
- No encrypted cache, loudness normalisation, gapless start or crossfade from our pipeline: `SupportsTransitions()` is false, so a track on this backend (or a next track that would stream on it) switches with a short gap and no fade (ADR-0247). Settings says so.
- Position resolution is about 500 ms (throttled `timeupdate`).
- One video per Load (the queue stays ours). YouTube Music's own autoplay is ignored.

## Tests

- `FallbackProtocol.*`: the message shape (13 malformed variants rejected), allowlists (path, suffix, label, userinfo and backslash tricks; http, wss and file schemes), script scope.
- `FallbackPageSync.*`: the volume is re-sent after a Load, on every state change (pause, resume, stall) and ad start or end, never on plain position ticks; play/pause is reconciled once per Load; an error event keeps that pending; other-track and stopped events.
- `FallbackProtocol.ControllerScriptHoldsTheWantedVolumeAgainstThePage`: the real controller script in the QuickJS sandbox with a scripted page (a fake `<video>` whose setters fire `volumechange`): a mute sent before the element exists is applied when it appears, YouTube restoring its volume is undone, a reset we never heard about is undone on the next pause, a fighting page is bounded, malformed values are ignored and big ones clamped.
- `PlaybackController.MuteHoldsOnTheFallbackAcrossTracksPausesAndFades`: with a fake backend, every volume handed to the fallback while muted is 0 (each load, pause and resume, a Connect fade).
- `BackendPolicy.*`: the startup decision table and per-track retry rules.
- `WebView2Runtime.*`: version parsing (channel suffixes, malformed and overflowing parts), numeric (not lexical) comparison, the minimum, and that `CheckInstalled` agrees with the pure check on this machine.
- `FallbackBackend.LIVE_PlaysPausesAndSeeks`: real YouTube Music, muted. Waits through any ad, then checks duration, seek accuracy and that pause holds.

## Android (14.4.4, ADR-0349)

The same page protocol, a different host: `WebViewFallbackDriver` implements `IFallbackBackend` over the WebView `FallbackPlayer.kt` keeps in `MainActivity` (1 x 1, transparent) while the app is on screen. The controller script is the one above, injected with `addDocumentStartJavaScript` for `https://music.youtube.com` only; messages come through `addWebMessageListener("unrecorded", …)` as JSON strings (the script wraps `window.unrecorded` into the `chrome.webview` shape). `FallbackViewHost` takes a message only from the main frame of exactly that origin and only if `ParsePageMessage` accepts it. Requests and navigations go through the same allowlists. Foreground only (ADR-0008): going to the background pauses, Play is refused there, and coming back doesn't resume by itself. A WebView without document-start scripts or message listeners gives `WebViewOutdated`. Tests: `FallbackViewHost.*`, `WebViewFallbackDriver.*` and `FallbackProtocol.ControllerScriptUsesTheAndroidStringChannel` on the desktop, and the emulator self-test (TESTING.md "Sign-in and fallback WebView tests").

## Open questions

- YTM's "Video paused. Continue watching?" prompt after long idle listening: not handled yet. The page pauses, and the engine sees Paused while it wants Playing. Decide whether to surface it in the UI or answer it.
- Showing the window for a bot check (`bVisible`) needs a UI affordance (P6/P7).
- Retry native automatically when a later canary passes (P6 playback controller).

## Which WebView2 runtime runs (ADR-0034)

```mermaid
flowchart TD
  start[CheckInstalled] --> fixed{WebView2Runtime folder next to the exe?}
  fixed -- yes --> sig{msedgewebview2.exe signed by Microsoft?}
  sig -- yes --> ver1{at least the minimum version?}
  ver1 -- yes --> useFixed[Use the fixed runtime]
  sig -- no --> warn[Warning, ignore it]
  ver1 -- no --> warn
  fixed -- no --> ever{Evergreen runtime at least the minimum?}
  warn --> ever
  ever -- yes --> useEver[Use the system runtime]
  ever -- no --> refuse[WebViewOutdated: sign-in and fallback refuse to start]
```

The login window, the fallback player and the sign-out profile wipe all use the runtime this check picks. For a dev build, `.\tools\webview2-fixed.ps1 -Cab <Microsoft.WebView2.FixedVersionRuntime.<ver>.x64.cab>` verifies and links one.

