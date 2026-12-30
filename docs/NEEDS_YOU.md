# Needs you

**When to read this:** to see what is waiting on the user (a sign-in, a decision, a second machine, a key). The dev board shows this table in its "Needs you" panel. Keep one row per item; when it's done, set its status to `done` and keep the row, so the history stays visible.

```mermaid
flowchart LR
    W["Work that only the user can unblock"] --> T["This table"]
    T --> B["Dev board: Needs you panel"]
    B --> U["User does it"]
    U --> D["Row set to done"]
```

Status is `open`, `waiting` (the user started it, something else is pending) or `done`. Kind: `sign-in`, `decision`, `hardware`, `key`, `test`, `account`.

| Status | Kind | What I need from you | What it unblocks | Area | Since |
|---|---|---|---|---|---|
| done | sign-in | Sign in to the AWS console in Chrome (the sign-in page is open), then say "go" | Turning on termination protection for both Jam servers (accidental deletion would lose their identity keys) | Jam servers | 2026-11-28 |
| done | account | Confirm the two AWS alert subscription emails | Alert emails reach you | Jam alerts | 2026-11-28 |
| waiting | test | Clean install test in Windows Sandbox: install `out\Unrecorded-<v>-setup.exe`, sign in, play a song, uninstall. First run 2026-11-28: install and sign-in fine, native player failed (fixed, ADR-0222); second run 2026-11-28 with the fixed installer: native playback works. Left: uninstall at the end and say whether anything stayed behind | Exit M9 (v1.0 installer) | Packaging | 2026-11-27 |
| done | decision | Whether and when to publish a release (v1.0.0 tag, GitHub release). Released 2026-11-28 at github.com/UnsignedCoder/unrecorded (public) | Releasing to more people | Packaging | 2026-11-27 |
| done | key | A code-signing certificate (or decide to stay unsigned). Decided: unsigned; the source is public to vet | No SmartScreen warning for people you send the installer to | Packaging | 2026-11-27 |
| open | hardware | Two signed-in copies of the app on THIS PC in one Jam while I run the drift meter (the Sandbox's audio can't be captured per process: tried 2026-11-28). The second test profile is ready in D:\ytm-drift\b; it needs one sign-in | 10.8.2 real audio drift measurement, Exit M10 | Jam | 2026-11-27 |
| open | test | 3 or more clients on different machines in one Jam, listening for audible sync | Exit M10 | Jam | 2026-11-27 |
| done | hardware | A second machine to run the 10,000-client load harness (the laptop tops out near 8,000). Not needed: parked with the scale-out (F1), 2026-11-28 | 11.8 | Jam scale-out | 2026-11-27 |
| done | decision | Whether to deploy the scaled-out Jam (Redis, several gateways) anywhere. Decided 2026-11-28: not now; moved to future considerations (F1) | Scale-out deployment | Jam scale-out | 2026-11-27 |
| open | key | An Anthropic or OpenAI-compatible API key for an optional live red-team run against the built-in assistant | 13.10 (optional part) | AI | 2026-11-27 |
| open | test | Pair Claude Desktop with the app and add a song to the queue through the consent prompt | Exit M13 | AI / MCP | 2026-11-27 |
| open | account | Spotify live check: in Settings > General > "Migrate & sync", follow the step-by-step guide to create your own Spotify developer app (the owner needs Spotify Premium; without it use the "Download your data" export), paste the Client ID, connect, "Read my library", migrate one small playlist; then pair it, preview, "Sync now", check both sides, Undo | Spotify migration verified on a real account; confirms the dashboard field names in the guide | Migration | 2026-11-28 |
| done | test | Open the app on your profile and try: personal Home from cache, a big playlist refresh, a library sync with the animations | Live check of cached pages (ADR-0180) | UI | 2026-11-28 |
| done | decision | Discord Rich Presence needs your own Discord application id. Done 2026-11-29: Unrecorded's own application 1576545733358915775 is built in (ADR-0233) | 9.6 Discord (tested only against a stand-in) | Windows | 2026-11-26 |
| open | decision | The miscellaneous standalone tools (M.1 stall watchdog, M.2 memory profiler, M.3 first-frame probe) need your go-ahead before they're split out | Miscellaneous tools | Tools | 2026-11-27 |
| open | account | Update this PC's system WebView2 Runtime: it is stuck at 149.0.4022.80 (exploited issues fixed in 157+). Edge > Settings > About Microsoft Edge, or Microsoft's Evergreen WebView2 installer. Packaged copies on this PC can't sign in until then; other apps using WebView2 are exposed too | Signing in with the packaged app on this PC | Windows | 2026-11-28 |
| open | account | Check your queue and history: two workers accidentally ran live tests on 2026-11-28 (since fixed: live tests now need an explicit opt-in). They played "Never Gonna Give You Up" (dQw4w9WgXcQ) for a few seconds with no sound, so your app's queue may have been replaced by that one track around 15:51, and YouTube Music history may show a play or two of it. Remove them if you like | A clean queue and history | Account | 2026-11-28 |
| done | decision | OK to deploy Connect to the two Jam servers? (Deployed 2026-11-28, 0.4.0, both verified) Each restarts for a few seconds (anyone in a Jam reconnects) and the alert emails fire, so I wait for your go | Connect working outside this PC; the phone remote | Connect | 2026-11-28 |
| open | test | Connect between two signed-in PCs: pair them (code or QR), move playback both ways (listen for a gap), control one from the other | 10.10 exit check | Connect | 2026-11-28 |
| open | test | Connect phone remote: after the deploy, scan the QR from the devices panel with your phone, pair, control both PCs | 10.10.6 on a real phone (also checks the QR code) | Connect | 2026-11-28 |
| done | decision | Should songs you pinned for offline count against the audio cache size limit (Settings > Storage)? Today they do: pinned files are never evicted, but they use up the limit, so a large pinned set leaves less room for the normal cache (`AudioCacheManager::EvictLocked`). The other choice is to count only unpinned audio against the limit, so pinned songs can grow past it | How the offline cache limit behaves; asked during the 2026-12-04 review, not changed in ADR-0235. Decided: only unpinned audio counts; pinned size shown separately (ADR-0240, 2026-12-28) | Cache | 2026-12-04 |
| done | decision | The Android package name (proposed `com.unsignedhub.unrecorded`). It's permanent once a release is out and is what developer verification registers. Decided 2026-12-29: `com.unsignedhub.unrecorded` | 14.2.1 manifest, 14.10 release | Android | 2026-12-29 |
| done | decision | UI stack sign-off: Qt 6.12 QML mobile shell (ADR-0252) with the 14.5.0 measured gate, or Compose from the start. Decided 2026-12-29: Qt QML, phone-first (the 14.5.0 gate still measures it) | 14.5, 14.6 | Android | 2026-12-29 |
| done | decision | minSdk 31 (Android 12, proposed, ADR-0260) or 30 (Android 11: more phones, but no NDK ICU and older security defaults). Decided 2026-12-29: Android 11+ (minSdk 30, ADR-0260 amended; utf8proc replaces NDK ICU) | 14.1.4, 14.2.1 | Android | 2026-12-29 |
| done | decision | On the phone: Premium-only native playback, plus the foreground-only fallback with ads for free accounts (proposed, ADR-0258), or Premium-only with no fallback. Decided 2026-12-29: the backup player with ads for free accounts (ADR-0258) | 14.4.4 | Android | 2026-12-29 |
| open | decision | Confirm what the phone leaves out (ADR-0262): assistant, Spotify migration, QML skins, visualizer deferred; MCP and Discord dropped; only 3 tabs (Explore inside Search) | 14.6 scope | Android | 2026-12-29 |
| open | hardware | A reference Android phone (mid-range, Android 11+, arm64) for the performance, battery and Bluetooth checks, plus a Bluetooth headset or car unit | 14.3.4, 14.5.0, 14.9 | Android | 2026-12-29 |
| open | sign-in | Sign in yourself in the Android login WebView on a test device (spike), so we learn whether Google allows it | 14.4.0 | Android | 2026-12-29 |
| open | key | The Android release signing key: create it and keep it off the build machine with a backup (losing it means losing the package name) | 14.10.1 | Android | 2026-12-29 |
| open | account | Android developer verification: a full Play Console developer account ($25, ID check) or the limited-distribution account, and registering the package name before the 2027 global rollout | 14.10.3, sideloading in 2027 | Android | 2026-12-29 |
| open | decision | Google Play later (AAB, Play App Signing, a `play` flavour) or GitHub sideload only | after M14 | Android | 2026-12-29 |
| done | test | Install the arm64 hello APK on your phone yourself (agents never touch it): build it with `cmake --build --preset android-debug --target app-android-hello_make_apk`, then `adb -s <your phone serial> install -r -t build\android-debug\tools\android-hello\android-build\build\outputs\apk\debug\android-build-debug.apk`, open "Unrecorded Hello" and say whether it shows "Qt Quick on android". It is debug-signed; uninstall it afterwards. Done 2026-12-30 on the user's test phone (S21 Ultra, Android 15; the user approved using it): installs, launches, renders | 14.0.4 (the last open 14.0 item) | Android toolchain | 2026-12-30 |
