# Android platform integration

> **When to read this:** touching anything under `engine/Private/Platform/Android`, `engine/Private/Platform/Posix`, `app/android/` (the Kotlin/Java sources, manifest and Gradle files), the media session service, the jsbox isolated service, the login WebView, the Keystore, link handling or Android packaging. The counterpart of [PLATFORM_WINDOWS.md](PLATFORM_WINDOWS.md). What moves and why is in [ANDROID_PORTABILITY.md](ANDROID_PORTABILITY.md); the screens are in [ui/MOBILE_UX.md](ui/MOBILE_UX.md); the decisions are ADR-0250 to ADR-0264.

**Status:** planned (Phase 14, 2026-12-29). Nothing here is built yet. The toolchain (14.0) is on `phase/14-android-toolchain`.

## Integration map

```mermaid
flowchart LR
    subgraph MAIN["App process (UID u0_aNNN)"]
        direction TB
        APPC["UnrecordedApplication (Kotlin)<br/>loads libytm_engine.so"]
        EH["EngineHost (C++)<br/>owns Engine; outlives activities"]
        subgraph UI["QtActivity subclass: MainActivity"]
            QML["Qt Quick UI<br/>app/qml/mobile"]
            BR["Bridges and models<br/>(shared with desktop)"]
            AUI["AndroidUi (JNI)<br/>haptics · dynamic colour ·<br/>insets · share sheet · keep-screen-on"]
        end
        PS["PlaybackService<br/>Media3 MediaSessionService"]
        EP["EnginePlayer<br/>SimpleBasePlayer mirror"]
        LA["LoginActivity<br/>android.webkit.WebView"]
        FB["Fallback WebView<br/>(foreground only)"]
        HOST["AndroidHost (Kotlin + JNI)<br/>implements IAndroidHost"]
        DLJ["DownloadJobService<br/>user-initiated data transfer"]
        LR["LinkRouter<br/>(shared, strict parse)"]
    end
    subgraph ISO[":jsbox (isolated UID, no permissions)"]
        JB["JsBoxService<br/>libytm_jsbox.so<br/>QuickJS + seccomp-bpf"]
    end
    subgraph SYS["System"]
        SUI["Notification · lock screen ·<br/>quick settings · output switcher"]
        BT["Bluetooth AVRCP · headset ·<br/>Wear OS · (Android Auto later)"]
        KS["Android Keystore<br/>(TEE / StrongBox)"]
        CM["ConnectivityManager"]
        CS["AndroidCAStore (system roots)"]
        CODEC["media.swcodec<br/>AAC decoder (AMediaCodec)"]
        AA["AAudio"]
    end
    APPC --> EH
    QML --> BR --> EH
    PS --> EP --> EH
    EP --> SUI & BT
    BT -->|"media buttons"| PS
    EH --> HOST
    HOST --> KS & CM & CS
    HOST -->|"bindIsolatedService +<br/>socketpair fd"| JB
    EH -->|"JSON lines over the fd"| JB
    EH --> CODEC & AA
    LA -->|"cookies over JNI<br/>(never QML)"| EH
    FB --> EH
    DLJ --> EH
    INT["Intents: unrecorded://, https Jam/Connect<br/>links, ACTION_SEND text/plain"] --> LR --> BR
```

## Process model and lifetime (ADR-0253)

| Process | What runs | Why |
|---|---|---|
| main | `UnrecordedApplication`, `EngineHost` + `Engine`, `MainActivity` (Qt), `PlaybackService`, `LoginActivity`, the fallback WebView host, `DownloadJobService`, `DownloadService` | one engine, one set of caches and locks; the service can call the engine directly (Qt can't call native code from a service in another process) |
| `:jsbox` | `JsBoxService` with `isolatedProcess="true"` and `useAppZygote="true"` | runs YouTube's player JavaScript with no permissions, no files and a syscall filter (ADR-0255) |
| WebView renderer | Chromium's own sandboxed renderer | the system's, for the login and fallback WebViews |
| `:restart` | `RestartActivity` (not exported, translucent, no history) | relaunches `MainActivity` in a fresh main process when Qt already ran in the current one (ADR-0292); it loads no native code |

**Lifetime:**

1. `UnrecordedApplication.onCreate` loads `libytm_engine.so` and nothing else. The `Engine` is created lazily by `EngineHost::Get()`, called from the first of `MainActivity` (the Qt `main()`), `PlaybackService.onCreate` (a media button with no UI), or `DownloadJobService`.
2. `EngineHost` constructs the `Engine` with an `AndroidHost` (implementing `IAndroidHost`, ADR-0251) and `Paths::InitialiseRoots(filesDir, noBackupFilesDir, cacheDir)`.
3. Destroying `MainActivity` (swipe away, rotation without `configChanges`, low memory) tears down the QML engine and the bridges' Qt objects. It never tears down `Engine`. The bridges reattach on the next `main()`.
4. With nothing playing, no download job and no activity, `EngineHost` releases the engine after 30 s: it flushes the settings and history, and the process may be cached or killed by the system. With playback paused, the session keeps the service alive for Media3's 10 minutes, then the service stops being foreground.
5. `ApplicationExitInfo` (API 30) is read at the next start into the diagnostic bundle (crash, ANR, low-memory kill, user stop).

`MainActivity` declares `configChanges` for orientation, screen size, smallest screen size, screen layout, density, keyboard, keyboard hidden, navigation, UI mode, font weight adjustment and font scale, so Qt handles resizes without recreating the activity. Qt supports one Qt activity ([how it works](https://doc.qt.io/qt-6/android-how-it-works.html)); `LoginActivity` is a plain non-Qt activity.

**14.2.0 spike (gate), result 2026-12-30 (ADR-0292):** run on the API 30 x86_64 emulator with `tools/android/spike-lifetime.ps1`, using a 440 Hz AAudio tone from `PlaybackService` in place of the player.

| Question | Stock Qt 6.12.1 | With the spike's changes |
|---|---|---|
| Engine `.so` survives `MainActivity` destruction while playing | no: `QtActivityBase.onDestroy` ends Qt's `main()` and calls `System.exit(0)`, killing the service and the tone | yes: `MainActivity` detaches Qt (retain flag, `terminateQtNativeApplication`, `setStarted(false)`) and `QT_ANDROID_NO_EXIT_CALL=1` stops the exit; same pid, tone keeps playing |
| Cold media button starts the engine with no UI | yes (`startedBy=service`, no `main()` run) | yes |
| Second `main()` in the same process | n/a (the process is gone) | **no**: `QtLoader` returns AlreadyLoaded and Qt's Java references are only rebuilt in `JNI_OnLoad`, so a forced second start aborts (`GetMethodID received NULL jclass`) |

So the design keeps the engine across activity destruction, but a new UI needs a new process. When `MainActivity` is created and Qt already ran in this process, it starts `RestartActivity` (process `:restart`), finishes, and exits. `RestartActivity` waits until the old pid is gone and relaunches `MainActivity` in a fresh process, which resumes playback. Measured: the new process was up 0.6 s after the exit and the tone resumed after a 1.56 s gap. 14.3 replaces the tone resume with Media3's playback resumption (`onPlaybackResumption`); 14.5 makes back non-finishing (`moveTaskToBack`), so the restart only happens after a swipe-away or a system kill of the activity.

Two findings that apply to the real service too: Qt's `QtActivity.dispatchKeyEvent` consumes media keys while it's in front, so `MainActivity` passes them on to the media session; and on API 30 the media-button `PendingIntent` must be mutable (see "Pending intents" below).

## Manifest

```xml
<manifest package="com.unsignedhub.unrecorded">  <!-- permanent app ID, user decision 2026-12-29 -->
  <uses-permission android:name="android.permission.INTERNET"/>
  <uses-permission android:name="android.permission.ACCESS_NETWORK_STATE"/>
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE"/>
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK"/>
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE_DATA_SYNC" android:maxSdkVersion="33"/>  <!-- API 34+ uses the job -->
  <uses-permission android:name="android.permission.RUN_USER_INITIATED_JOBS"/>
  <uses-permission android:name="android.permission.WAKE_LOCK"/>
  <uses-permission android:name="android.permission.POST_NOTIFICATIONS"/>              <!-- download progress only; the media notification is exempt -->

  <application
      android:name=".UnrecordedApplication"
      android:allowBackup="false"
      android:fullBackupContent="false"
      android:dataExtractionRules="@xml/data_extraction_rules"
      android:networkSecurityConfig="@xml/network_security_config"
      android:usesCleartextTraffic="false"
      android:extractNativeLibs="false"
      android:enableOnBackInvokedCallback="true"
      android:localeConfig="@xml/locales_config">

    <activity android:name=".MainActivity"            android:exported="true"
              android:theme="@style/Theme.Unrecorded.Starting"
              android:launchMode="singleTask"         android:taskAffinity=""
              android:configChanges="…see above…"     android:windowSoftInputMode="adjustResize">
      <intent-filter> MAIN / LAUNCHER </intent-filter>
      <intent-filter> VIEW, BROWSABLE, DEFAULT; scheme "unrecorded" </intent-filter>
      <!-- App Links (https, Jam host, autoVerify) wait for a Jam domain: ADR-0321 -->
      <intent-filter> SEND; mimeType "text/plain" </intent-filter>
    </activity>

    <activity android:name=".LoginActivity" android:exported="false" android:taskAffinity=""/>

    <service android:name=".PlaybackService" android:exported="true"
             android:foregroundServiceType="mediaPlayback">
      <intent-filter> androidx.media3.session.MediaSessionService, android.media.browse.MediaBrowserService </intent-filter>
    </service>

    <service android:name=".JsBoxService" android:exported="false"
             android:isolatedProcess="true" android:useAppZygote="true"
             android:process=":jsbox"/>

    <receiver android:name=".MediaButtonReceiver" android:exported="true">  <!-- extends Media3's; known media keys only -->
      <intent-filter> android.intent.action.MEDIA_BUTTON </intent-filter>
    </receiver>

    <provider android:name=".ShareFileProvider" android:exported="false"
              android:grantUriPermissions="true" android:authorities="${applicationId}.share">
      <meta-data android:name="android.support.FILE_PROVIDER_PATHS" android:resource="@xml/share_paths"/>  <!-- cache-path share/ and diagnostics/ only -->
    </provider>
  </application>
</manifest>
```

**Rules:**

- **Exports:**
  - Every component is `exported="false"` unless it's in this table: `MainActivity` (launcher and links), `PlaybackService` and `MediaButtonReceiver` (required by Media3 and the system).
  - Every exported entry point treats its input as hostile. `MainActivity` hands link and share text to `LinkRouter` (the desktop's strict parser and allowlist, shared). It never loads a URL from an intent into a WebView, and never starts another component from an intent extra (no intent redirection).
- **Pending intents:**
  - Every `PendingIntent` is `FLAG_IMMUTABLE` with an explicit component. One exception, API 30 only: the media session's media-button `PendingIntent` (`setMediaButtonReceiver`) is `FLAG_MUTABLE` with an explicit component, because the system adds the `KeyEvent` with `fillIn`; an immutable one arrives with no key (seen in the 14.2.0 spike). API 31+ uses `setMediaButtonBroadcastReceiver(ComponentName)` and no `PendingIntent`. `MediaButtonReceiver` reads only the key code from it.
  - `taskAffinity=""` on every activity plus `singleTask` on the main one blocks task hijacking (StrandHogg; minSdk 30 is past the Android 10 platform fix).
- **Media controllers:** `PlaybackService.onConnect` accepts the system UI, `ControllerInfo.isTrusted()` callers (Bluetooth, Assistant, the system media resumption) and our own package. Others get the session's default read-only commands: no custom commands, no "play from search/URI".
- **No content provider other than the share `FileProvider`** (`ShareFileProvider`, ADR-0325, ADR-0323; the debug APK's test-only providers aside). It shares only `cacheDir/share/`, which the share-card flow writes to, and `cacheDir/diagnostics/`, where the diagnostic bundle goes. Both are cleaned after 1 hour. Read permission is granted only per-intent to the share target (no "Dirty Stream" surface: we never receive files through our own provider, and imports come from `ACTION_OPEN_DOCUMENT` streams, never from a sender-chosen file name).
- **`android:extractNativeLibs="false"`:** libraries load straight from the APK, 16 KB-aligned (ADR-0260). That also satisfies target-37's read-only `System.load` rule.

## Media session, notification, focus and buttons (14.3, ADR-0254)

```mermaid
sequenceDiagram
    participant UI as Qt UI (foreground)
    participant PS as PlaybackService
    participant EP as EnginePlayer (SimpleBasePlayer)
    participant E as Engine (Player, miniaudio/AAudio)
    participant AF as AudioManager
    UI->>PS: startForegroundService (user pressed Play)
    PS->>EP: create, session = MediaSession(EP)
    EP->>AF: requestAudioFocus(USAGE_MEDIA, CONTENT_TYPE_MUSIC)
    AF-->>EP: GRANTED
    EP->>E: Play (stream opens only now: Android 17 rule)
    E-->>EP: PlaybackSnapshot (state, position, item, queue window)
    EP-->>PS: invalidateState() → notification, lock screen, AVRCP
    AF-->>EP: LOSS_TRANSIENT_CAN_DUCK
    EP->>E: SetDuckGain(0.2)
    AF-->>EP: LOSS
    EP->>E: Pause (no auto-resume)
```

- **One mapping:** `MediaSessionState` (shared, pure) turns `PlaybackSnapshot` into title, artist, album, artwork, duration, state and available commands, as for SMTC. Artwork bytes come from `ThumbnailCache`, re-encoded to a ≤ 512 px bitmap.
- **Commands:**
  - Play, pause, next, previous, seek (when a duration is known), shuffle and repeat.
  - Custom: Like (a toggled icon) and Close (stops and clears the queue).
  - The compact notification shows Previous, Play/Pause, Next ([media controls](https://developer.android.com/media/implement/surfaces/mobile)).
- **Audio focus is ours.** We use no ExoPlayer, so it isn't automatic:
  - Request on play.
  - Pause on `LOSS`, and don't resume.
  - Pause on `LOSS_TRANSIENT`, and resume only if we paused for it.
  - Duck through the engine's gain on `LOSS_TRANSIENT_CAN_DUCK`.
  - Abandon on stop.
  - During a Jam as guest, losing focus pauses local output but keeps the session's sync state.
- **Becoming noisy:** a context-registered `ACTION_AUDIO_BECOMING_NOISY` receiver (while playing only) pauses.
- **Resumption:** `onPlaybackResumption` returns the last song cued (ADR-0221), so "play" on Bluetooth or the system's media resumption card works from a cold process.
- **Foreground rules:**
  - Started only from a foreground user action, or from a media button, which the system allows.
  - Android 15+ forbids starting a mediaPlayback service from `BOOT_COMPLETED`, so there's no autostart (ADR-0262).
  - Media3 stops being foreground 10 minutes after pause.
- **Locks:** a partial `WakeLock` and a `WifiLock` (`WIFI_MODE_FULL_HIGH_PERF`, which API 34+ holds as a low-latency lock), both named `unrecorded:playback`, are held only while the engine wants playback (Playing, or Buffering to play), and released on pause (ADR-0335).
- **Android Auto (later):** `PlaybackService` becomes a `MediaLibraryService` with a browse tree (Home shelves, Library playlists, Downloads) and search.

**As built (14.3, ADR-0330 to ADR-0336):**

| Piece | File | What it does |
|---|---|---|
| `PlaybackService` | `package/src/.../PlaybackService.kt` | `MediaSessionService`; builds the session in `onCreate` and `addSession`s it; `onConnect` allowlist; Like, Close (and the debug fixture command) as custom commands; locks, focus and the noisy receiver follow the engine; reports its foreground state to the output gate; `setForegroundServiceTimeoutMs(600_000)` |
| `EnginePlayer` | `EnginePlayer.kt` | `SimpleBasePlayer` over `EngineSession`'s snapshot; one-song timeline; commands complete when the engine shows them; `wrap()` sends Next/Previous to the engine |
| `EngineSession` | `EngineSession.kt`, `native/PlaybackJni.cpp` | the natives: snapshot as JSON (`PlaybackSessionState` + like), commands, duck gain, thumbnails, foreground state; up-calls `onNativeChanged` and `onForegroundWanted` |
| `AudioFocus` | `AudioFocus.kt` | request/abandon, duck to 0.2 through the engine, pause on transient loss and resume if we were playing, pause and abandon on loss |
| `MediaButtonReceiver` | `MediaButtonReceiver.kt` | known media keys only, rebuilt intent to Media3's receiver |
| `ThumbnailBitmapLoader` | `ThumbnailBitmapLoader.kt` | artwork from the engine's `ThumbnailCache`, https only, bounded |
| `QtLifetime` | `QtLifetime.kt` | the 14.2.0 spike's Qt switches, always on (ADR-0292, ADR-0336) |
| Output gate | `native/EngineHost.cpp`, `engine/.../Player.cpp` | AAudio opens only while the service is foreground; the stream stops on pause (ADR-0331) |
| Fixture mode (debug) | `native/PlaybackFixtures.cpp`, `MainActivity.kt` | offline tones in the audio cache, dead proxy, `DEBUG_FIXTURES`, `DEBUG_PLAY`, `DEBUG_JAM` (ADR-0334) |
| Test helpers (debug) | `package/debug/src/.../selftest/SessionProbe.kt`, `FocusProbe.kt` | a Media3 `MediaController` test; a second focus client in `:focusprobe` |

**Verified on the emulators, 2026-12-31** (`tools/android/playback-check.ps1`, every check on API 30 and API 37; fixture tracks only, no network):

| Check | How |
|---|---|
| Notification, session, title, artwork | `dumpsys notification --noredact`, `dumpsys media_session` (title, `PLAYING`, Like and Close custom actions) |
| Foreground before output (Android 17 rule) | Play then Home at once: playing, service `isForeground=true`, `output gate open` logged before `AAudioStream_requestStart` |
| Media buttons | play, pause, next, previous: `cmd media_session dispatch` on API 37, `input keyevent` on API 30 (the dispatch command crashes Media3 1.11.2 there, ADR-0333); `input keyevent` `MEDIA_PLAY_PAUSE`, `HEADSETHOOK`, `MEDIA_PLAY` on both |
| Test controller | `am instrument … selftest.SessionProbe`: commands offered, play, pause, seek, position advances, next, previous, Like toggles and restores |
| Focus | `FocusProbe`: `GAIN_TRANSIENT_MAY_DUCK` ducks and keeps playing, `GAIN_TRANSIENT` pauses then resumes, `GAIN` pauses with no resume and we leave the focus stack (`dumpsys audio`) |
| Headphones unplugged | `AUDIO_BECOMING_NOISY` sent as the system (adb root, then unroot): pauses |
| Screen off and Doze | `KEYCODE_SLEEP` 30 s, then `deviceidle force-idle` 30 s: still playing, wake and Wi-Fi locks held; paused with the screen off (a media key on API 37, the noisy broadcast on API 30, which doesn't route injected keys while the screen is off): wake lock released |
| Jam with the screen off (14.3.6) | API 37 guest, desktop `ytm-cli jam-client` host, local server through `adb reverse`: 6 min 43 s screen-off playing, 9 song changes, drift median 23 ms, p95 56 ms, max 103 ms (ADR-0336; procedure in TESTING.md) |
| Locks | `dumpsys power` "Wake Locks" and `dumpsys wifi` "Locks held": present while playing, gone while paused |
| Process killed, then a media button | the system restarts the service; a play media button resumes the cued song |
| Foreground stop after pause | `-FgsTimeout`: paused 10 min 30 s, the service has left the foreground |

**Not emulated** (no emulator can show these; there is no phone testing): a real Bluetooth headset or car head unit over AVRCP (the session side is what `dispatch` and the test controller drive), a phone call taking focus (the call path is the platform's; the focus change it causes is what `FocusProbe` sends), OEM battery managers that kill foreground services, and the sound itself through a real output.

## Login, fallback and cookies (14.4, ADR-0258)

| Concern | Rule |
|---|---|
| WebView instances | exactly two kinds, both in the main process and the same data directory: the `LoginActivity` WebView and the fallback player WebView. QtWebView is not used. No other WebView may be added without an ADR |
| Settings | `javaScriptEnabled` true; `allowFileAccess`, `allowContentAccess`, `allowFileAccessFromFileURLs`, `allowUniversalAccessFromFileURLs` false; `setSafeBrowsingEnabled(true)`; `mixedContentMode = NEVER_ALLOW`; `setSupportMultipleWindows(false)`; third-party cookies off; `setGeolocationEnabled(false)`; no `WebChromeClient` permission grants (camera, mic, MIDI denied) |
| Navigation | `shouldOverrideUrlLoading` → `IsAllowedLoginNavigation` (shared C++, over JNI): https only, accounts.google.com / music.youtube.com / www.youtube.com / consent hosts. Anything else opens nowhere (not the browser). Fallback: music.youtube.com only |
| Requests | `shouldInterceptRequest` blocks hosts outside the allowlist (the fallback's list from the desktop) |
| Bridges | **no `addJavascriptInterface`**. Fallback controller: `WebViewCompat.addDocumentStartJavaScript(script, {"https://music.youtube.com"})`; messages: `addWebMessageListener("unrecorded", {"https://music.youtube.com"}, …)`, each message parsed by the shared strict parser (desktop's `FallbackMessage`) |
| Cookies | on landing on music.youtube.com with `SAPISID` present: `CookieManager.getCookie("https://music.youtube.com")` → JNI → `CredentialStore` (Keystore-sealed `cookies.bin`). The string is wiped from the Java side right after (best effort: Java strings can't be zeroed; it lives in one local only). Never logged, never passed to QML |
| User agent | the WebView's own; no stripping of `; wv`. The engine's InnerTube calls use the same UA string with these cookies (14.4.0 spike confirms it doesn't trip anything) |
| Sign-out | `CookieManager.removeAllCookies` + `flush`, `WebStorage.deleteAllData`, `WebView.clearCache(true)`, `clearFormData`, delete `app_webview/`, wipe `cookies.bin` |
| Fallback lifetime | attached to `MainActivity` while it's visible; paused when the app goes to the background (free-tier YouTube doesn't play in the background either); never inside the service |
| cookies.txt import | `ACTION_OPEN_DOCUMENT` (`text/plain`); parsed in memory by the desktop's importer; the URI is not persisted |

**As built (2027-01-01, ADR-0347 to ADR-0351).** The Kotlin side is `LoginActivity.kt`, `FallbackPlayer.kt`, `WebLockdown.kt` (the settings above, a `WebChromeClient` that denies permissions, popups and file choosers, and the one `shouldInterceptRequest` gate), `WebProfile.kt` (the wipe) and `WebBridge.kt` (the JNI surface; natives registered by `app/android/native/WebJni.cpp`). Details beyond the table:

- The engine opens `LoginActivity` through `PlatformLogin` and waits; the activity hands the cookie header over JNI and gets a code back (AUTH.md "Android"). Not exported, `taskAffinity=""`, excluded from recents, `FLAG_SECURE`, and `filterTouchesWhenObscured` on its root view. It sets YouTube's consent cookie (`SOCS=CAI`) so the EU consent page doesn't stand between sign-in and the cookie capture.
- Settings also include `saveFormData` off and `javaScriptCanOpenWindowsAutomatically` off; DOM storage stays on (Google's sign-in needs it).
- A main-frame request goes through the navigation check (login or fallback list), every sub-resource through `FallbackProtocol::IsAllowedRequest`; a refused one gets an empty 403, so nothing reaches the network.
- The fallback's listener only carries strings: the desktop's controller script wraps `window.unrecorded` into the `chrome.webview` shape and JSON-encodes both ways (ADR-0349). Only the main frame's reply proxy gets commands. A WebView without `DOCUMENT_START_SCRIPT` or `WEB_MESSAGE_LISTENER` makes the fallback refuse with `WebViewOutdated`.
- Sign-out's wipe also clears HTTP-auth data, deletes `cache/WebView/`, and retries the deletes 20 x 250 ms while Chromium closes its files.
- **Tested** on the API 30 and API 37 emulators by `tools/android/login-selftest.ps1` (TESTING.md "Sign-in and fallback WebView tests"), with made-up pages for Google's hostnames and nothing on the network (ADR-0348).

## Storage and secrets (ADR-0259)

| Path | Holds | Backed up? |
|---|---|---|
| `filesDir/` | `settings.json`, `metadata.json`, `themes/`, `listening.db`, lyrics nudges, Connect device names | no (backups off) |
| `noBackupFilesDir/` | `cookies.bin`, `cache_key.bin`, `jam-key.bin`, `connect/` keys, assistant key (later), `cache/audio/` (audio cache + downloads, encrypted `.ytmc`) | never |
| `cacheDir/` | thumbnails, page and detail caches, lyrics cache, player JS cache, `share/` | never; the system may purge it |
| `app_webview/` | WebView profile (login + fallback) | never; wiped on sign-out |

**Keystore (`SecretProtector`, Android implementation):**

- **Key:** alias `unrecorded.secrets.v1`, AES-256, `PURPOSE_ENCRYPT | PURPOSE_DECRYPT`, `BLOCK_MODE_GCM`, `ENCRYPTION_PADDING_NONE`, `setRandomizedEncryptionRequired(true)`. `setIsStrongBoxBacked(true)` when `FEATURE_STRONGBOX_KEYSTORE` is present, with a fallback on `StrongBoxUnavailableException`.
- **Envelope `UNRA` v1:** magic, version, key level (TEE/StrongBox), the 12-byte IV, then ciphertext with tag. AAD is the header plus the purpose string.
- **Lost key:** a key invalidated or missing (factory reset, restore to a new device, OEM bug) makes the blob unreadable. The engine treats that as signed out and an empty cache, deletes the blobs, and logs the reason without data.
- **Prompts and limits:** no user-auth or unlocked-device requirement. One key per purpose keeps us far under target 37's 50,000-key cap.
- **Bridge (ADR-0293):** Kotlin's `AndroidHost.seal`/`open`/`deleteKey` behind `IAndroidHost`; `KeyPermanentlyInvalidatedException` and `UnrecoverableKeyException` come back as NotFound, which the envelope reports as `KeyLost`. The key level is `KeyInfo.securityLevel` on API 31+ and `isInsideSecureHardware` on API 30.
- **Tested on the API 30 emulator:** `tools/android/host-selftest.ps1` (seal, open, wrong AAD, tampering, another purpose, delete then `KeyLost`); `tools/android/backup-check.ps1` puts marker files in `files/`, `no_backup/`, `cache/`, `databases/` and `shared_prefs/`, backs up a control package and then the app through the local transport: bmgr answers "Backup is not allowed" and the store holds nothing of the app. Device-to-device transfer (API 31+, `dataExtractionRules`) isn't exercised by `bmgr` on API 30.

**Who can read what:**

| Attacker | Cookies | Cache audio | History |
|---|---|---|---|
| Another app (no root) | no (app sandbox) | no | no |
| Backup / device transfer | no (excluded) | no | no |
| `adb backup` / USB debugging without root | no (`allowBackup=false`) | no | no |
| Stolen phone, locked, no root | no (FBE until first unlock; then app sandbox) | no | no |
| Root or a kernel exploit, or malware with our UID | yes (can use the Keystore key) | yes | yes |
| Our own jsbox after a QuickJS escape | no (isolated UID, no files) | no | no |

## Network, TLS and proxies (ADR-0257)

- **curl + OpenSSL 3.5 LTS:**
  - TLS 1.2+ with HTTP/2 and brotli as on desktop.
  - CA bundle: `AndroidHost.systemRoots()` returns the DER certificates of the `AndroidCAStore` aliases with the `system:` prefix, refreshed at each start (Android 14+ updates them through Mainline). The engine builds a PEM blob for `CURLOPT_CAINFO_BLOB`.
  - User-added CAs are never trusted.
- **Network Security Config** (applies to the WebViews and any Java networking): no cleartext, system trust anchors only, no user anchors, even in debug builds (debug may add a `debug-overrides` entry for a local test CA only).
- **Proxy:** `ConnectivityManager.getDefaultProxy()` (a global or per-network HTTP proxy) is passed to curl. PAC URLs are not evaluated, and we fall back to direct, logged.
- **Network kind:** `registerDefaultNetworkCallback` gives online/offline, `NOT_METERED`, `VALIDATED`, plus Data Saver from `getRestrictBackgroundStatus()`. These feed `NetworkKind` and the quality and download policy (ADR-0263; the engine's table is ADR-0342, the download hold ADR-0343). On the emulator: `adb shell svc wifi disable` (mobile data only, metered) and `adb shell cmd netpolicy set restrict-background true` (Data Saver).
- **Jam and Connect:** the curl WebSocket API. The served leaf certificate comes from `CURLINFO_CERTINFO` for the identity binding (ADR-0190).
- **Tested (14.1.3, `tools/android/host-selftest.ps1`, API 30 emulator):** `systemCaRoots()` returned 138 DER roots and not the user CA the script installs; curl with those roots refuses a server signed by that user CA ("SSL peer certificate ... was not OK"), and accepts it as a control when the CA is added. A global `http_proxy` reaches curl's terms through `SystemProxy`.

## Downloads (14.7.2, ADR-0354, ADR-0355)

The engine owns the queue and does the work; the system decides when it may. `DownloadHost` connects the two.

```mermaid
stateDiagram-v2
    [*] --> Idle: engine suspended
    Idle --> Scheduled: something is pending and the app is visible
    Scheduled --> Running: network matches (onStartJob) or the service starts
    Running --> Scheduled: network lost (onStopJob returns true)
    Running --> Idle: queue empty, or Cancel
    Scheduled --> Idle: Cancel in the app
    note right of Running
        SetDownloadsSuspended(false)
        notification with progress and Cancel
    end note
```

| | API 34+ | API 30 to 33 |
|---|---|---|
| Runs in | `DownloadJobService`, job 4101, `setUserInitiated(true)` | `DownloadService`, foreground type `dataSync` |
| Wi-Fi only | the job's constraint (`NOT_METERED`), and the engine's own policy | the engine's policy; the service stays and says "Waiting for Wi-Fi" |
| Network lost | the system stops the job and runs it again when the network is back | the engine holds the queue (ADR-0343) |
| Awake | the job | a partial wake lock while bytes can move |
| Killed for memory | the system runs the job again | `START_STICKY`; from API 31 a restart in the background may be refused, and the queue waits for the app |
| Reboot, force stop, task manager Stop | the queue waits until the app is opened | the same |

- **Notification:** channel `downloads` (low importance), id 41, updated at most once a second. Cancel goes through `DownloadCancelReceiver` (not exported). Without the notification permission downloads still run.
- **Without the UI:** a job can start the process. `EngineHost` then makes the engine with the network policy saved in `no_backup/network-policy.json`.
- **Files:** `no_backup/cache/audio`, finished tracks as `.ytmc` and unfinished ones as `.part`, both encrypted ([CACHE_AND_ENCRYPTION.md](engine/CACHE_AND_ENCRYPTION.md)).

## The JS sandbox (14.1, ADR-0255)

```mermaid
sequenceDiagram
    participant E as Engine (JsSandbox, Android)
    participant H as AndroidHost
    participant S as JsBoxService (:jsbox, isolated UID)
    E->>E: socketpair(AF_UNIX, SOCK_STREAM)
    E->>H: AttachJsBox(instance = "jsbox_<n>", fd_child)
    H->>S: bindIsolatedService(BIND_AUTO_CREATE, instance)
    S-->>H: Binder (one transaction, ATTACH)
    H->>S: ATTACH(ParcelFileDescriptor), caller UID checked
    S->>S: seccomp-bpf (TSYNC, no new privs): socket → EPERM; exec/ptrace/bpf/perf/keyctl/mount… → SIGSYS
    S->>S: loop thread: QuickJS 256 MB heap, 16 MB stack, interrupt deadline, watchdog
    E->>S: {"id":1,"op":"load","source":"…"} (JSON lines)
    S-->>E: {"id":1,"ok":true}
    E->>S: {"id":2,"op":"call","fn":"ytmSolve","args":["…"]}
    S-->>E: {"id":2,"ok":true,"result":"…"}
    Note over E,S: reply later than timeout + 0.5 s → E unbinds and closes; next call binds "jsbox_<n+1>"
    Note over E,S: op past timeout + 1 s → the box's watchdog _exits; E sees the socket close
    Note over E,S: 60 s idle → unbind and close; the box reads EOF and exits
```

- **The loop is shared.** `RunJsBoxLoop` (`jsbox/JsBoxLoop.h`) serves the desktop's stdio and Android's socket; `libytm_jsbox.so` is `jsbox/Android/` around it.
- **No new attack surface on the binder.** No AIDL: `JsBoxService` answers one transaction, `ATTACH` (interface token, the app's UID only, one `ParcelFileDescriptor`), and accepts one socket per process (ADR-0338).
- **The isolated process gets nothing else.** It has no intents, no content resolver use, no files, and no network: isolated processes have no `INTERNET` and the seccomp filter blocks socket creation anyway. The filter is ours, on top of the zygote's (ADR-0337); `userfaultfd` stays allowed for ART's GC.
- **A replaced box is invisible upstream.** `JsSandbox::CurrentBox()` changes when a box starts; `CipherSolver` then loads the solver and the cached player into the new box before solving (ADR-0338).
- **The solver ships as APK assets.** `assets/ejs` is copied to `noBackupFilesDir/jsbox/ejs` at start; `CipherSolver` checks its SHA-256 before each load.
- **`Inspect()` proves the boundary in tests.** It returns the UID (isolated, 90000 to 99999 within the user), `Seccomp` from `/proc/self/status` (2), whether our own filter is in, NoNewPrivs, and the errno of `socket(AF_UNIX)`, `socket(AF_INET)` and of opening the app's data folder. `HostSelfTest` checks them on a fresh and on a rebound box (ADR-0339).
- **Tested (14.1.6, `tools/android/host-selftest.ps1 -PlayerFixture …`, API 30 and API 37 emulators):** isolated UIDs from 90000, `Seccomp: 2` with our filter, `socket()` → `EPERM`; a wedged box times out at the host in about 0.8 s and the next call gets a new pid; the idle unbind ends the process; the watchdog closes the socket 1.2 s into a 200 ms op; the 256 MB heap cap stops a memory bomb in 1 to 1.5 s with the box still usable; the recorded player `b485e332` preprocesses in the box (9 s on the API 30 emulator, 16 s on API 37) and solves its recorded 3 signature and 3 n pairs, also after the box was replaced.

## Audio output and decoding (ADR-0256)

- **Output:** miniaudio, AAudio backend only (`MA_ENABLE_ONLY_SPECIFIC_BACKENDS`, `MA_ENABLE_AAUDIO`).
  - Performance mode `POWER_SAVING` when the screen is off, `NONE` otherwise.
  - Usage `MEDIA`, content type `MUSIC`.
  - On a device disconnect, the stream reopens on the new default route.
- **Decoding:** `AndroidAacDecoder` reads fMP4 samples with our parser (behind `Mp4Validator`) and feeds `AMediaCodec` in synchronous mode on the decode thread, emitting PCM float.
  - A codec error on one track skips that track with the desktop's "corrupt track" message. Three in a row stop playback with a clear error.
- **Loudness, limiter, gapless and crossfade:** unchanged; they sit above the decoder (ADR-0235, ADR-0247).

## The phone UI's system calls: `AndroidUi` (14.2.6, ADR-0325)

```mermaid
flowchart LR
    subgraph Kotlin["MainActivity + AndroidUi (main thread)"]
        SNAP["snapshot: insets + cutout (dp), font scale,<br/>animator scale, TalkBack, dark mode,<br/>battery restriction, notifications, palette (API 31+)"]
        CALLS["performHaptic · moveTaskToBack · pickFile ·<br/>share · setKeepScreenOn · setObscuredTouchFilter ·<br/>openSystemSettings · requestNotifications ·<br/>signingCertificateSha256"]
        BACK["OnBackAnimationCallback (API 34+)"]
    end
    subgraph Cpp["MobilePlatformAndroid.cpp → MobilePlatform (GUI thread)"]
        STATE["UpdateSystemState → Theme, ThemeManager, QML"]
        API["haptic() · keepScreenOnFor() · shareText()/shareFile() · ..."]
        GEST["backGestureStarted/Progressed/Cancelled"]
    end
    SNAP -- "nativeSystemState" --> STATE
    BACK -- "nativeBackGesture" --> GEST
    API -- "static JNI calls" --> CALLS
```

- **Start:** the natives live in Qt's UI library, which loads after `onCreate`. The C++ backend binds them (`registerNativeMethods`) and calls `AndroidUi.onNativeReady()`; only then does Kotlin push anything.
- **Snapshot:** pushed on attach, resume (permissions may have changed), `onConfigurationChanged` (font scale, dark mode; `configChanges` keeps the activity), every layout pass (insets, cutout), a `ContentObserver` on `ANIMATOR_DURATION_SCALE` and the TalkBack listener; deduplicated, and logged as `ytm.ui state: api=… insets(t,b,l,r)=… font=… animator=… flags=… palette=…` (flags: 1 TalkBack, 2 dark, 4 battery-restricted, 8 notifications). Insets come from `rootWindowInsets` (system bars and the display cutout); Qt's own insets listener (its `SafeArea`) stays in place, and the shell takes the larger of the two.
- **Haptics:** `View.performHapticFeedback` on the decor view, so the system's touch-feedback setting applies; logged as `ytm.ui haptic: constant=… performed=…`.
- **Window flags:** `keepScreenOnFor(reason, on)` and `filterObscuredTouchesFor(reason, on)` count reasons in C++; Kotlin sets `FLAG_KEEP_SCREEN_ON` (full-screen lyrics while playing) and `filterTouchesWhenObscured` on the decor view and every child (any confirmation sheet).
- **Share:** C++ refuses empty text, non-local or missing files, and types other than `image/*` and `text/*` (no HTML, no SVG). Kotlin copies the file under a random name into `cache/share/` (at most 20 MB; files older than 1 h are removed at attach), and shares it through the `FileProvider` with `FLAG_GRANT_READ_URI_PERMISSION` and `ClipData` on that one intent.
- **Settings pages:** `battery` (`ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS`, the list; never the direct request, which Play restricts), `notifications` and `app`. `requestNotifications()` asks for `POST_NOTIFICATIONS` on API 33+ while Android still shows the dialog, and opens the app's notification settings otherwise.
- **Predictive back (ADR-0327):** registered in `onResume` after Qt's own callback, so it wins; the commit is sent to the activity as the Back key, the same path as Qt's.
- **Splash (ADR-0328):** `Theme.Unrecorded.Starting` + `installSplashScreen()` (androidx core-splashscreen, so API 30 too), kept until `main()` calls `QAndroidApplication::hideSplashScreen` on the first frame, at most 3 s.
- **Not on the phone:** `AiBridge` and `MigrationBridge` are left out of the Android UI module (their engine halves are compiled out, ADR-0262), so the assistant has no tools there and the Spotify client id key is refused.
- **Tested on the emulators (2027-01-01, `tools/android/ui-check.ps1`, TESTING.md):** API 30 and API 37 each `RESULT ok` with 0 failures: cold start with the splash handed over on the first frame and the engine after the window; font scale 2.0, animator scale 0 and 0.5, dark and light mode reach `MobilePlatform`; the tall cutout (API 30: top inset 24 → 48 dp; API 37: its punch hole is already as deep, 48 dp, and the inset covers it); dynamic colour off on API 30, and on API 37 a new system palette changes the colours read (`accent500` #598154 → #D5423A); six haptic kinds reach `performHapticFeedback` (`performed=true`) and an unknown kind is refused; keep-screen-on set and cleared in `dumpsys window`; the obscured-touch filter; the share sheet for text and for a PNG through the FileProvider, HTML and remote URLs refused; a document picked in DocumentsUI comes back as a copy in `cache/picked/`; the battery list; notifications (the settings page on API 30, the permission dialog on API 37); the certificate; `moveTaskToBack`; predictive back on API 37 (started, cancelled, invoked). An emulator can't show how a haptic feels or which colours a real wallpaper gives. A later API 30 rerun, with the final script after the emulator had rebooted, passed everything except the cutout step. That emulator applied no cutout from the overlay at all: `dumpsys window` showed an empty `DisplayCutout`, so the app correctly kept 24 dp. Rerun it on a freshly booted ytm-api30 before relying on that step.

## Links and sharing

| Input | Handling |
|---|---|
| `unrecorded://…` (VIEW) | `LinkRouter` (shared): the same strict grammar and allowlist as the desktop. Jam and Connect links **prefill** the join or pair sheet and never act on their own (ADR-0076) |
| `https://<jam host>/j/…` (App Links, verified) | not yet: the Jam servers have no domain (IP certificates, ADR-0186), so nothing can be verified (ADR-0321) |
| `ACTION_SEND text/plain` (shared from another app, a camera QR scan, the YouTube app) | the text is searched for one music.youtube.com / youtube.com / youtu.be / Jam / Connect URL; first match goes to `LinkRouter`; anything else goes into the search field. Never fetched blindly |
| Share out (song, playlist, lyrics card) | `Intent.createChooser(ACTION_SEND)`: text links as `text/plain`; share cards as a PNG through the `FileProvider` with a per-intent read grant |
| Clipboard | "Copy link" writes plain text; we never read the clipboard on our own. Pairing codes and the Jam join token copied to the clipboard are marked `ClipDescription.EXTRA_IS_SENSITIVE` (API 33+), so the system's clipboard preview hides them |

**As built (14.2.4, ADR-0320):** `LinkIntents.kt` takes VIEW (`unrecorded:` only) and SEND (`text/plain`, at most 8 KB) in `MainActivity.onCreate` (not on a restore or a launch from recents) and `onNewIntent`, keeps up to 4 until Qt's `main()` drains them, and logs only the source and length. `AndroidLinks.cpp` hands them to `LinkInbox`, which decides with `LinkIntake` (`app/Private/Platform/`): VIEW goes to `LinkRouter` whole; SEND finds the first `https://`, `http://` or `unrecorded://` that starts a word, trims trailing punctuation and routes it; text without a link of ours becomes a search suggestion (controls removed, at most 200 characters). The inbox keeps actions until the shell calls `ready()` (cold start). `MLinkIntake.qml` in `MShell` opens pages at once (album, artist, playlist) and asks with a sheet for everything else: "Play this song?", "Join this Jam?" (prefilled; joins only on a tap), "Search for this?". A refused link shows a snackbar. Since the APK runs the shell (ADR-0326), `main()` binds `AndroidLinks` before the window loads. Links then wait in the inbox through the startup animation and the first run, and `MLinkIntake` takes them once the shell exists.

## Tapjacking, overlays and screenshots

- **Overlays:** sensitive surfaces (sign-in, the Connect pairing confirmation, "Sign out", "Delete downloads", Jam host permissions) set `filterTouchesWhenObscured` on their root views. The Qt surface goes through `AndroidUi.setObscuredTouchFilter(true)` while such a sheet is open. Android 12+ already blocks untrusted overlay touches by default.
- **Screenshots:** `FLAG_SECURE` is **not** set app-wide (people screenshot their music), only on `LoginActivity`, so a password field never ends up in the recents thumbnail.

## Crash handling and diagnostics

**As built (14.2.5, ADR-0322 to ADR-0324):** `Diagnostics.kt` installs the Java crash writer first in `UnrecordedApplication.onCreate` (main process) and reads `getHistoricalProcessExitReasons` on a worker thread after the engine library loads: every exit newer than the last one seen (`noBackupFilesDir/exit-seen`) that is a crash, native crash, ANR, low-memory kill, signal, init failure or excessive-resource kill becomes `files/crash/crash-<time>-exit-<reason>.txt`. Native-crash tombstones (protobuf, API 31+; Android 11 keeps none) and ANR traces go through `CrashTrace` (`engine/Private/Diagnostics/`, a bounded parser): signal, fault address, abort message (URL queries removed) and the crashing thread's frames with build IDs; for an ANR only the `main` thread. The newest 20 reports are kept. "Share diagnostic bundle" runs `DiagnosticBundle` (the desktop's, which now also reads `files/crash`) into `cache/diagnostics/` and opens `Intent.createChooser` with a `ShareFileProvider` URI (authority `<package>.share`, shared with `AndroidUi.share`; roots `cache/share/` and `cache/diagnostics/` only, not exported, read grant per intent; merged 2027-01-01, ADR-0323, ADR-0325). Settings > About shows "Share diagnostic bundle" and the number of crash reports (`MobilePlatform.shareDiagnosticBundle`, `crashReports`); bundles older than an hour are deleted. The file log in `files/logs` is on from `EngineHost::InitialiseDirs`. Debug builds: `am start -n com.unsignedhub.unrecorded/.MainActivity -a com.unsignedhub.unrecorded.action.TEST_CRASH --es kind java|native` and `...action.SHARE_DIAGNOSTICS`. The unstripped libraries are copied to `<build>/symbols/<abi>/` on every build (BUILD.md).

- **Native crashes:**
  - Android's tombstones (`ApplicationExitInfo.getTraceInputStream` for native crashes, API 30+) are read at the next start.
  - The diagnostic bundle (Settings → About → Create diagnostic bundle) holds the trace (symbolised offline with our unstripped `.so` from the release artefacts), the log ring buffer, versions and exit reasons. It's redacted exactly like the desktop bundle.
  - It's shared by the user through the share sheet. Nothing is uploaded automatically.
- **Java crashes:** a default `UncaughtExceptionHandler` writes the stack trace to `filesDir/crash/` before chaining to the system handler.
- **ANRs:** `ApplicationExitInfo` reasons `ANR` go into the bundle. StrictMode (debug builds) flags disk and network on the main thread.
- **Logging:** `YTM_LOG` goes to the file log in `files/logs` and to `__android_log_write` with tag `Unrecorded`: every level in debug builds, Warning and up in release (any app with `READ_LOGS` on a rooted or debug device, and `adb logcat`, can read logcat; ANDROID_PORTABILITY.md, Core/Logger). Implemented in `engine/Private/Platform/Android/LogSink.cpp`. The redaction rules are the same as on desktop: no cookies, tokens, URLs with signatures, or user names.

## Features

| Feature | Android |
|---|---|
| Media controls | the media session (notification, lock screen, Bluetooth, Wear OS); Android Auto later |
| Single instance | `singleTask` + `onNewIntent` |
| Autostart | none (Android 15 forbids mediaPlayback from boot) |
| Keep-awake | wake lock + Wi-Fi lock while playing; `FLAG_KEEP_SCREEN_ON` on the lyrics screen |
| Track-change notification | none (the media notification updates; ADR-0262) |
| Haptics, dynamic colour, insets, predictive back | `AndroidUi` (Kotlin) and `MobilePlatformAndroid.cpp` (ADR-0325, section above) |
| Share | Android share sheet (`MobilePlatform.shareText`/`shareFile`, ADR-0325) |
| Downloads | user-initiated data transfer job (API 34+), with a progress notification; on API 30 to 33, a `dataSync` foreground service limited to the active download batch (ADR-0355, "Downloads" below) |
| Update check | notify-only (opens the GitHub release in the browser); `play` flavour has it compiled out (ADR-0261) |

## Packaging (14.10, ADR-0260, ADR-0261)

- **Build:** Qt 6.12.1 for Android (arm64-v8a + x86_64), NDK r30, JDK 21, Gradle 9.5.1, AGP 9.2.1, through `qt-cmake` and `androiddeployqt`.
  - CMake sets `QT_ANDROID_PACKAGE_SOURCE_DIR` to `app/android/`, `QT_ANDROID_MIN_SDK_VERSION 31`, `QT_ANDROID_TARGET_SDK_VERSION 37`, and `QT_ANDROID_BUILD_ALL_ABIS` for release.
  - The vcpkg triplets are `arm64-android` and `x64-android` with `VCPKG_CMAKE_SYSTEM_VERSION 31`, from the same pinned baseline.
  - Toolchain details are 14.0 (`phase/14-android-toolchain`).
- **Release artefact:** `Unrecorded-<version>-arm64-v8a.apk`. An x86_64 APK is built in CI for the emulator tests only, not published.
- **Size:**
  - R8 shrinking for the Kotlin/Java part.
  - Only the Qt modules we import are deployed (Quick, QuickTemplates, Layouts, Effects, Svg, Network if needed); no Qt Quick Controls styles, QtWebView or Qt Multimedia.
  - Native libraries are stripped in the APK, with the unstripped ones kept as release artefacts for symbolication.
  - Budget < 30 MB, gate 35 MB.
  - Trimmed from Qt's defaults (14.2.1, ADR-0290): Qt's storage permissions are removed in the manifest (`tools:node="remove"` for `READ/WRITE/MANAGE_EXTERNAL_STORAGE` and `READ_MEDIA_*`); the `qmltooling` plugins (QML debugger and profiler) and every image-format plugin except JPEG and WebP (album art) are excluded in `build.gradle`'s `packaging.jniLibs`; Qt's `qtprovider` FileProvider is not declared.
- **Gradle dependencies (14.2.1, ADR-0289):** our APK build is Gradle 9.9.4 (wrapper hash pinned) and AGP 9.2.1, with Kotlin pinned to 2.4.21. `google()` serves only `com.android.*`, `androidx.*` and `com.google.android.*`; everything else comes from Maven Central. `app/android/package/gradle/verification-metadata.xml` pins the SHA-256 of every artifact the build resolves, so Gradle refuses any other file. Bumping a dependency means regenerating it (BUILD.md) and running the DEPENDENCIES.md checks.
- **Alignment check:** `zipalign -c -P 16 -v 4` and a `llvm-readelf -l` check that every `LOAD` segment is aligned to ≥ 16 KB. Both fail the packaging script.
- **Signing:**
  - `apksigner sign` with v2 + v3 schemes (v1 isn't needed at minSdk 30), using a release key outside the repository (NEEDS_YOU: custody).
  - `apksigner verify --print-certs` runs in the release workflow, and its SHA-256 must match the published fingerprint.
- **Release assets:** the APK, `SHA256SUMS` (one file with the desktop assets) and a GitHub build provenance attestation, the same as the desktop.
- **Version:** `versionName` = the release version; `versionCode` = `major*10000 + minor*100 + patch`, monotonic.
- **Developer verification:** register the package name and signing key with Google's developer verification before the 2027 global rollout ([developer verification](https://developer.android.com/developer-verification)). Until then, sideloading works as today. ADB installs are exempt.
- **Play (later):**
  - `./gradlew bundlePlayRelease` builds the AAB with Play App Signing and the upload key.
  - Data safety form: no data collected by us; sign-in with Google happens in the WebView.
  - Target API per Play's rule (36 now, ADR-0260 targets 37).

## Tasks (from the plan)

| Plan item | Where it lands here |
|---|---|
| 14.1 engine portability | Platform/Posix, Platform/Android, `IAndroidHost`, OpenSSL, jsbox service |
| 14.2 platform layer | process model, `EngineHost`, `AndroidHost`, manifest, network, Keystore, links, crash handling |
| 14.3 playback service | media session, focus, buttons, resumption, locks |
| 14.4 login | login and fallback WebViews, cookies.txt import, sign-out |
| 14.7 downloads | UIDT jobs, network policy, "Downloads" |
| 14.10 packaging | build, size, alignment, signing, release |

## Open questions / to fill in during implementation

- **Engine survival:** answered by the 14.2.0 spike (ADR-0292): the engine survives, Qt can't re-enter `main()`, and a new UI restarts the process through `RestartActivity`.
- **Seccomp:** answered by 14.1.6 (ADR-0337): the isolated process installs its own filter on the API 30 and API 37 images; the fallback (process isolation alone) stays in the code for a release that refuses it.
- **WebView sign-in:** does the music.youtube.com sign-in work in an Android WebView today? Which UA should the engine send with the cookies? The 14.4.0 spike answers both: the user signs in themselves on the API 37 emulator with `tools/android/login-spike.ps1` (AUTH.md "14.4.0 spike"). Prepared, not run yet.
- **Native AAC on devices:** the `AMediaCodec` AAC decoder's behaviour on HE-AAC (itag 139) across OEMs.
- **CT:** Certificate Transparency for native curl traffic (a known gap; OpenSSL's CT support with a log list, or leave the gap and rely on pinned hosts and the Jam identity proof).
- **System roots:** the exact path of the updatable Conscrypt CA store on Android 14+ if `AndroidCAStore` ever stops listing it (unverified).
- **minSdk 30:** decided by the user (Android 11+, ADR-0260); confirm the active-device share at release anyway.
