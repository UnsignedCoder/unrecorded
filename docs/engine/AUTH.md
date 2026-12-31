# Auth

> **When to read this:** touching login, cookie import, `cookies.bin`, SAPISIDHASH signing, or account/brand switching.

**Status:** Planned (Phase 1)

## Login and cookie capture

```mermaid
sequenceDiagram
    autonumber
    participant U as User
    participant LW as LoginWindow<br/>WebView2
    participant G as accounts.google.com
    participant Y as music.youtube.com
    participant CS as CredentialStore
    participant AM as AccountManager
    U->>LW: Sign in
    LW->>G: navigate, allowlisted hosts only
    G-->>LW: redirect after sign-in
    LW->>Y: lands on music.youtube.com
    LW->>LW: CoreWebView2CookieManager reads SAPISID, __Secure-3PAPISID, SID, HSID, SSID, APISID, LOGIN_INFO
    LW->>CS: Save cookies, DPAPI encrypted
    LW->>LW: destroy window
    CS-->>AM: cookies, engine side only
    AM->>Y: account/account_menu
    Y-->>AM: name, handle, avatar, channel, Premium flag
    alt Premium
        AM-->>U: native engine enabled
    else not Premium
        AM-->>U: FallbackBackend only, ads intact
    end
```

If Google blocks the embedded login, the user imports a Netscape `cookies.txt` instead. It lands in the same `CredentialStore`. `CookieJar::ParseNetscapeFile` keeps youtube.com cookies only (never google.com's, whose same-name `SID`/`SAPISID` would overwrite YouTube's) and drops expired ones. The expiry is read checked (`CookieJar::ParseExpiry`, ADR-0236): unsigned seconds, an optional fraction, or empty/0 for a session cookie; a line with anything else there (`never`, `-5`, `123abc`, an overflowing number) is skipped as invalid instead of being kept as a never-expiring session cookie.

## Request signing

```mermaid
flowchart LR
    CS["CredentialStore<br/>cookies.bin, DPAPI"] -->|SAPISID| H["SapisidHash<br/>CNG SHA-1"]
    TS["unix ts"] --> H
    O["origin<br/>https://music.youtube.com"] --> H
    H --> HDR["Authorization:<br/>SAPISIDHASH ts_hash"]
    HDR --> C["InnerTube Client.Post"]
    AU["X-Goog-AuthUser"] --> C
```

`SAPISIDHASH <ts>_<sha1(ts + " " + SAPISID + " " + origin)>`, computed with Windows CNG SHA-1.

## Accounts and brand accounts (1.7.3)

```mermaid
flowchart LR
    subgraph S["One Google browser session (cookies.bin)"]
        G0["Google account<br/>X-Goog-AuthUser: 0"]
        G1["Google account<br/>X-Goog-AuthUser: 1"]
        B0["Brand account<br/>page id under 0"]
        G0 --- B0
    end
    L["GET /getAccountSwitcherEndpoint<br/>(fallback: account/accounts_list)"] -->|ParseAccountsList<br/>validated ids| AL["AccountListEntry[]<br/>name · handle · avatar · AuthUser · page id"]
    AL --> SW{"SwitchIdentity"}
    SW --> ID["AccountIdentity<br/>AuthUser 0..9, page id = 10..32 digits"]
    ID --> H["every request:<br/>X-Goog-AuthUser: N<br/>X-Goog-PageId + context.user.onBehalfOfUser (brand)<br/>SAPISIDHASH unchanged"]
    ID --> F["per-identity files<br/>metadata-KEY.json · queue-KEY.json · listening-KEY.db"]
    ID --> ST["settings.json<br/>account.auth_user · account.page_id"]
```

Every account signed in to the same Google session shares one cookie set, so one `cookies.bin` covers all of them. The engine picks which one a request acts as with an `AccountIdentity`:

- **Google accounts** are indexed by `X-Goog-AuthUser` (0, 1, 2 …), the order Google signed them in.
- **Brand accounts** (channels) under one of them are selected with the page id, sent as `context.user.onBehalfOfUser` and, as the web client does with a delegated session, the `X-Goog-PageId` header.
- **SAPISIDHASH does not change.** It signs `ts + SAPISID + origin`; SAPISID belongs to the session, not the account.
- **ytcfg per account.** `ContextBootstrap` fetches `https://music.youtube.com/?authuser=N` for a non-zero index and caches which index the config belongs to (`FetchedForAuthUser`), because `IS_SUBSCRIBER` and `DATASYNC_ID` are per account. For a brand account `DATASYNC_ID` becomes `<pageId>||<userId>` (the web client's delegated form), which PoToken binding reads.

**Recon (2026-11-27, read only, the user's Chrome).** Opening the avatar menu and then "Switch account" on music.youtube.com sends `GET /getAccountSwitcherEndpoint` (cookies only, the answer starts with `)]}'`). The answer is `{"code":"SUCCESS","data":{…}}`; `data.actions[0].getMultiPageMenuAction.menu.multiPageMenuRenderer.sections[]` holds `accountSectionListRenderer`s, one per Google account, each with `accountItemSectionRenderer.contents[]` of `accountItem`s (`accountName`, `accountPhoto`, `channelHandle`, `accountByline`, `isSelected`, `isDisabled`, `hasChannel`) and `serviceEndpoint.selectActiveIdentityEndpoint.supportedTokens[]`: `accountStateToken`, `offlineCacheKeyToken`, `accountSigninToken.signinUrl` (`/signin?…&authuser=N&next=…`) and `datasyncIdToken` (`<userId>||` for a Google account). The session had five Google accounts (AuthUser 0 to 4) and no brand account under the active one, so the brand-account shape (`pageIdToken.pageId`, `pageid=` in the sign-in URL, a delegated `datasyncIdToken` `<pageId>||<userId>`) is taken from how YouTube's web client and yt-dlp read it; the parser accepts all three. No raw capture was kept: the answer holds names and emails, so only the redacted shape went into `tests/fixtures/synthetic/accounts_list.json`.

### Switching

```mermaid
sequenceDiagram
    autonumber
    participant UI as Title bar / Settings
    participant EB as EngineBridge
    participant E as Engine (pool, IdentityMutex)
    participant IT as InnerTubeClient
    UI->>EB: switchAccount(row)
    EB->>E: SwitchIdentity(identity of that row)
    E->>IT: FetchAccountsList (1 request)
    alt not listed or disabled
        E-->>EB: NotFound, list refreshed
    else listed
        E->>E: stop playback, flush playback reports, save queue
        E->>IT: SetIdentity (AuthUser, page id)
        E->>E: Library.Rebind + warm start, open listening-KEY.db, load queue-KEY.json
        E-->>EB: Events::IdentityChanged
        E->>IT: account_menu (+ ytcfg for the AuthUser), backend decision
        E-->>EB: AccountChanged, BackendChanged
        EB->>EB: persist account.auth_user / account.page_id
        EB-->>UI: identityChanged: pages rebuilt from the start page
    end
```

- **Per-identity state:** library cache, queue and listening history live in per-account files. Since 1.7.4 they are named by the **account key** (below) once the engine has seen it in an accounts list; until then (offline first run of this version) by `AccountIdentity::StorageSuffix()` (16 hex digits of SHA-256 over the AuthUser index and page id, the 1.7.3 scheme). The page id never appears in a file name. The legacy owner keeps the old unsuffixed names, so existing installs see no change. A library sync that started for the previous identity cannot publish into the new one (`LibraryCacheManager` epoch).
- **Shared state:** the audio cache, offline pins, thumbnails, lyrics cache and lyrics nudges. They hold no account data.
- **Sign-in and sign-out** reset to the default identity: another session's AuthUser indices can mean other people.

### Stale identities (security)

```mermaid
stateDiagram-v2
    [*] --> Active: startup with account.auth_user / page_id (or the default account, 1.7.4)
    Active --> Check: startup (always, signed in: one list request), or a 401/403 as a non-default identity (at most every 10 min)
    Check --> Active: still listed (by account key, else by index), or the list request failed (offline)
    Check --> GoogleAccount: brand page id gone, its Google account listed
    Check --> Default: Google account gone
    GoogleAccount --> [*]: IdentityChanged(bDegraded) + toast
    Default --> [*]: IdentityChanged(bDegraded) + toast
```

A brand account the user lost access to must not fail every request. The engine never retries a failed request as another identity by itself (a like or playlist edit would land on the wrong account); it re-checks the accounts list and switches as a whole, with a toast that says why (`AccountDirectory::ChooseStartIdentity`, which falls back to `AccountManager::ChooseFallback` when no account key is known).

### Default account and stable account keys (1.7.4)

```mermaid
flowchart TD
    S["Background startup, signed in"] --> W["Warm start (no request):<br/>default key's last-seen identity from accounts.json,<br/>else account.auth_user / page_id;<br/>files named by the cached key"]
    W --> L["FetchAccountsList: 1 rate-limited request"]
    L -->|failed, offline| K["Keep the warm start<br/>(cached mapping)"]
    L -->|ok| U["AccountDirectory.Update<br/>accounts.json: known rows + legacy_owner"]
    U --> C{"ChooseStartIdentity"}
    C -->|"default key listed, enabled"| D["the default account<br/>(wherever Google put it)"]
    C -->|"default missing or unset:<br/>remembered key listed"| R["the remembered account,<br/>re-anchored to its new AuthUser"]
    C -->|"remembered key gone"| F["owner's account (brand) or the first account<br/>degraded + toast"]
    C -->|"no key known"| I["1.7.3 index rule<br/>(ChooseFallback)"]
    D & R & F & I --> X{"identity or file suffix<br/>differs from the warm start?"}
    X -->|yes| SW["SwitchIdentityLocked<br/>IdentityChanged → bridge persists auth_user/page_id"]
    X -->|no| DB["DecideBackend"]
    C -. "default set but not listed" .-> N["Events::DefaultAccountUnavailable<br/>toast: Your default account isn't signed in,<br/>so Unrecorded opened NAME."]
```

**Why.** `X-Goog-AuthUser` is a position in the browser session, not an identity. An added account is appended (seen live 2026-11-27: the original stayed `authuser=0`, the new one became 1), but the positions shift when an account in front of another signs out or the session is rebuilt in a different order. Before 1.7.4 such a shift had two effects: the remembered start identity silently pointed at another person, and the per-identity files (keyed by index, unsuffixed for AuthUser 0) loaded the previous account's library, queue and listening history for the new one.

**Account key.** `AccountListEntry::AccountKey` is 16 lower-case hex digits, the first 8 bytes of SHA-256 over `gaia=<userId>|pageid=<pageId>` (`AccountDirectory::MakeAccountKey`). The user id comes from the item's `datasyncIdToken` (`<userId>||` for a Google account, `<pageId>||<userId>` for a brand account, which names the owner), else `accountStateToken.obfuscatedGaiaId`. It must be 1 to 64 ASCII digits; otherwise the key stays empty and the item is counted as parser drift (never logged with values). A brand account and its owner get different keys (the page id differs); the same account at another AuthUser keeps its key. The raw ids are never stored, logged or handed to the UI; only the hash is. If a brand item ever came without a `datasyncIdToken`, its key would come from `obfuscatedGaiaId`, which may be the brand's own id: the same channel could then get a second key, which only means a fresh library for it, never another person's.

**`accounts.json`** (data folder, engine-owned, written with `WriteFileAtomic`, hand-editable so every value is validated on load; a broken or oversized file is the same as none):

```json
{ "version": 1, "legacy_owner": "<key>", "known": [ { "auth_user": 0, "page_id": "", "key": "<key>" } ] }
```

- `known`: who sat where in the last successful accounts list (startup, `ListAccounts`, `SwitchIdentity`). A list without any key (parser drift) keeps the previous mapping, so file names don't change under the user. Sign-in and sign-out forget the rows (another session's indices mean other people) but keep `legacy_owner`; after a sign-in the engine fetches the list once so the new session's first account opens its own files, not whoever sat at index 0 before.
- `legacy_owner`: the account that owns the unsuffixed `metadata.json`, `queue.json`, `listening.db`. Set once, from the first list this version sees: the key of AuthUser 0 without a page id, because every earlier version wrote those files as AuthUser 0. **Caveat:** if Google already renumbered before this version first ran, the new AuthUser 0 inherits the old files; nothing on disk can tell. The user can fix it by editing `legacy_owner`.
- **File suffix** for an identity: key known → `""` for the legacy owner, else `-<key>`; key unknown (offline first run) → the 1.7.3 index suffix. The 1.7.3 index-suffixed files of other accounts (`metadata-<indexhash>.json` …) are left on disk untouched: after a reorder they can't be attributed safely. Those accounts start with an empty library that the account-switch sync fills.
- `Engine::GetListeningDbPath()` returns the database as opened, so a later list that re-maps keys can't point Liner Notes or MCP at another file mid-session.

**Default account.** `account.default_key` in settings.json (`EngineOptions::DefaultAccountKey`, Engine API v13), written only by `EngineBridge::setDefaultAccount(row)` / `clearDefaultAccount()` (or `ytm-cli accounts --set-default <authuser>[:<pageid>]` / `--clear-default`). It wins over the remembered identity at every start while it is in the session (listed and enabled). If it isn't, the remembered account opens and `Events::DefaultAccountUnavailable{OpenedName}` produces the toast; a user switch during the session is still remembered as before, the default only applies at the next start. The startup check replaces 1.7.3's `VerifyIdentity` and costs one accounts-list request on every signed-in start (1.7.3 skipped it for the first account).

### Removing an account (v16, ADR-0220)

```mermaid
flowchart LR
    S["Settings > Switch account<br/>Remove (not the active row)"] --> C["Confirm dialog<br/>(says Google keeps it signed in)"]
    C --> B["EngineBridge::removeAccount(row)<br/>clears the default first if it was this one"]
    B --> E["Engine::RemoveAccount(key)<br/>IdentityMutex held"]
    E --> D["accounts.json: removed += key"]
    E --> F["delete metadata / queue / listening(.db, -wal, -shm) / cache/pages<br/>named by that key (unsuffixed only for the legacy owner;<br/>never the files in use, never through a link)"]
    D --> L["ListAccounts marks bRemoved<br/>menu hides it, Settings lists it under<br/>Removed from Unrecorded (Add back)"]
    D --> R["ResolveIdentity / SwitchIdentity<br/>never pick a removed account"]
```

Google has no per-account sign-out on the web: every account signed in to one browser session goes out together ("Sign out of all accounts"). So "signing out of another profile" in Unrecorded means removing it from the app:

- **What happens:** the key is added to `accounts.json` `"removed"`; the account leaves the title bar's account menu and the switcher (Settings lists it under "Removed from Unrecorded" with **Add back**); its per-account files on this PC are deleted (library copy, queue, listening history with its quarantined and backup copies, cached pages, cached albums and artists): `AccountFiles` is the one list the binding and the removal share (ADR-0224), and links are skipped, never followed. Shared caches (audio, thumbnails, lyrics) stay. If it was the default account, the default is cleared.
- **What it can't do:** the account stays in Google's session inside `cookies.bin` and the login profile. The dialog and the Settings note say so; a full **Sign out** (all accounts) ends it, and then the user signs back in with only the accounts they want.
- **Guards:** the active account can't be removed (sign out instead); rows without a key can't be removed (nothing stable to remember them by); `SwitchIdentity` refuses a removed identity; at start, `ResolveIdentity` chooses among the remaining accounts only, and if the fallback rule lands on a removed first account it takes the first remaining one.
- **Lifetime:** removals survive a new list and adding another account (sign-in); a full sign-out clears them, so the next session starts clean. Only keys (hashes) are stored; names never.

## Design decisions

| Decision | Detail |
|---|---|
| Login in WebView2 | A `LoginWindow` with a navigation filter locked to `accounts.google.com`, `*.google.com` and `music.youtube.com`. It shares its WebView2 environment with the fallback player. |
| Minimum WebView2 runtime | `RunInteractiveLogin` checks `WebView2Runtime::CheckInstalled()` before opening any window. Below `157.0.4341.46` (CVE-2026-125350 fix) it returns `WebViewOutdated` and the UI asks the user to update Edge WebView2; the password is never typed into a runtime with a known exploited bug (ADR-0022) |
| Cookie import fallback | Netscape `cookies.txt`, for when Google blocks embedded sign-in. |
| Storage | `cookies.bin` in `%APPDATA%\Unrecorded`: DPAPI (user-bound) plus, with a TPM, an AES-GCM layer whose key is wrapped by a TPM key (machine-bound). See "At-rest protection" below (ADR-0140). |
| Secrets never leave the engine | Cookies are never logged, never committed and never handed to the UI layer. `Logger::Redact` is a safety net only. |
| Premium gate | Non-Premium accounts get the fallback player so ads still play (doc §8.1). |
| Re-auth | InnerTube 401 triggers re-auth (see `INNERTUBE.md`). |
| Identities | `AccountIdentity` (AuthUser 0..9, page id of 10 to 32 digits) is only built through `Make()`, which validates it; ids come from untrusted responses and a hand-editable settings file (ADR-0130). |
| Account switcher endpoint | `GET /getAccountSwitcherEndpoint`, what the web client calls, with InnerTube `account/accounts_list` as the fallback (ADR-0131). |
| Stable account keys | Per-account files and the remembered identity follow a hash of the Google user id + page id, not the AuthUser index, which Google renumbers (ADR-0173). |
| Default account | `account.default_key`, resolved at startup with the same single accounts-list request (ADR-0174). |

## At-rest protection (M0-09, ADR-0140)

```mermaid
flowchart LR
    J["CookieJar JSON"] --> D["DPAPI protect<br/>user-bound, app entropy"]
    D --> Q{"TPM usable?"}
    Q -->|no| B1["cookies.bin = DPAPI blob<br/>(pre-0140 format)"]
    Q -->|yes| K["random 256-bit K"]
    K --> G["AES-256-GCM(K, DPAPI blob)<br/>AAD = envelope header"]
    K --> W["RSA-OAEP wrap of K<br/>TPM key, Platform Crypto Provider<br/>user-scoped, non-exportable"]
    G --> B2["cookies.bin = UNRT envelope"]
    W --> B2
```

```mermaid
sequenceDiagram
    participant E as Engine start
    participant CS as CredentialStore
    participant SP as SecretProtector
    participant T as TPM
    E->>CS: Load()
    CS->>SP: Unprotect(blob)
    alt UNRT envelope
        SP->>T: NCryptDecrypt (unwrap K), ~90 ms
        SP->>SP: AES-GCM open, then DPAPI unprotect
    else DPAPI-only (older build)
        SP->>SP: DPAPI unprotect
        CS->>SP: Protect again (TPM), write atomically
        Note over CS: migrated in place, the old file is kept on failure
    end
    SP-->>CS: cookies
```

| Attacker | Before | Now |
|---|---|---|
| Another Windows user, offline disk theft, backups | blocked (DPAPI) | blocked |
| Stolen `cookies.bin` plus the user's DPAPI master keys, password or hash, decrypted elsewhere | **decrypts** | blocked: the wrap key never leaves this TPM |
| Malware running as the user on this PC | decrypts | **still decrypts** (it can ask the TPM too). A mitigation, not a fix |
| TPM cleared, new motherboard, roaming profile on another PC | (DPAPI only) | the session can't be opened: sign in again |

`CryptoError` (tampered, wrong user, TPM key gone) means "sign in again". `DeviceError` (the TPM failed this time) leaves the file alone.

## Tasks (from the plan)

- [ ] 1.2.1 `LoginWindow` (WebView2) with the navigation allowlist
- [ ] 1.2.2 Cookie capture through `CoreWebView2CookieManager`, then destroy the window
- [ ] 1.2.3 Netscape `cookies.txt` import
- [ ] 1.3 `CredentialStore`: DPAPI `cookies.bin`, never logged, never exposed to UI
- [ ] 1.4.1 `SapisidHash` with CNG SHA-1
- [ ] 1.4.2 Unit test with a known vector
- [ ] 1.7.1 `AccountManager`: name, handle, avatar, channel from `account/account_menu`
- [ ] 1.7.2 Premium detection and fallback routing
- [x] 1.7.3 Brand account and AuthUser switching (ADR-0130, ADR-0131)
- [ ] 1.8.1 `ytm-cli whoami` prints the name and `premium: true`

## Security rules

- Log under `LogAuth`, but never the cookie values, the hash input or the `Authorization` header.
- Account names, handles, emails and page ids are never logged. Logs name an identity by its storage key and AuthUser index only.
- Tests use synthetic cookies. Real captures stay in `local/`.
- Sign-out deletes `cookies.bin` **and wipes the WebView2 profile** (below). A failed wipe is returned to the caller as `IoError` and logged as a Warning, never ignored.

## Sign-out (M6 security pass)

The WebView2 profile `<local>/webview2-login` holds Google's own session cookies (SID, HSID, `__Secure-*`), which outlive `cookies.bin`. The login window and the fallback player share it (ADR-0021), so both must be gone before it can be wiped.

```mermaid
sequenceDiagram
    autonumber
    participant UI
    participant E as Engine::SignOut (pool thread)
    participant LW as Login thread
    participant PC as PlaybackController
    participant FB as FallbackBackend (STA)
    participant W as Wipe thread (STA, hidden WebView2)
    UI->>E: SignOut
    E->>LW: request_stop (WM_CLOSE) + join
    E->>E: CredentialStore.Clear, drop cookies, invalidate context
    E->>E: block GetFallback, take the FallbackBackend
    E->>PC: DetachFallback (stop it, unhook callback)
    E->>FB: destroy (closes WebView2, joins thread)
    E->>W: DeleteLoginProfile
    W->>W: WebView2Runtime::CheckInstalled
    W->>W: Profile2.ClearBrowsingDataAll
    W->>W: Controller.Close, wait BrowserProcessExited (15 s cap)
    E->>E: RemoveProfileDirectory (20 x 250 ms retries)
    E->>E: unblock fallback, DecideBackend (signed out)
    E-->>UI: ok, or IoError "profile could not be deleted"
```

- A sign-in that completes after sign-out was requested is discarded (`Cancelled`), so it can't resurrect the session.
- Below the minimum WebView2 version the clear step is skipped (logged) and only the folder is deleted; deleting the folder removes the data either way.
- `ytm-cli logout` runs the same `DeleteLoginProfile` and exits non-zero if the folder survives.

## Android (14.4, ADR-0258, ADR-0347 to ADR-0351)

The engine's sign-in code is the desktop's: `RunInteractiveLogin` → `LoginOptions` → a cookie jar → `CredentialStore` (Keystore-sealed `cookies.bin`, PLATFORM_ANDROID.md). Only the window differs. On Windows the engine owns a WebView2 window on its own thread; on Android an activity can only be started by the system, so the engine asks for one and waits (`PlatformLogin`, ADR-0347).

```mermaid
sequenceDiagram
    autonumber
    participant E as Engine (pool thread)
    participant PL as PlatformLogin
    participant K as WebBridge.kt (JNI)
    participant LA as LoginActivity (main thread)
    participant G as accounts.google.com
    participant CS as CredentialStore
    E->>PL: Run(mode, stop token, 30 min)
    PL->>K: launchLogin(mode)
    K->>LA: startActivity (FLAG_SECURE, no JS bridge)
    LA->>G: ServiceLogin / AddSession, allowlisted https only
    G-->>LA: lands on music.youtube.com
    LA->>K: CookieManager.getCookie(music.youtube.com)
    K->>PL: nativeDeliverCookieHeader (PlatformLogin::ParseCookieHeader, needs SAPISID)
    PL-->>E: CookieJar (the native copy of the header is zeroed)
    E->>CS: Save
    LA->>LA: finish
```

- **One sign-in at a time.** `PlatformLogin` holds one pending request; a second `Run` fails with `InvalidState`. Cancel (the toolbar button or Back), the 30-minute timeout and the engine's stop token (sign-out during sign-in) all end it as `Cancelled`/`Timeout`; the last two also close the screen through the closer upcall. A `LoginActivity` started with nothing waiting (a stale task, a recreated process) closes at once and loads nothing.
- **Modes.** Sign in (`ServiceLogin?service=youtube&passive=true`), add an account (1.7.3, `AddSession`), and import a cookies.txt (below). The engine's `SignIn(Done, bAddAccount)` picks the first two; `EngineBridge.importCookies()` asks `PlatformLogin` for the third.
- **What crosses JNI.** The cookie header string goes Kotlin → C++ once and is parsed there; the C++ copy is wiped with `SecureMemory::Zero`. A Java `String` can't be zeroed: it lives in one local and is dropped. Kotlin never logs it and nothing hands it to QML. The answer back is a code (delivered, no session yet, refused, not a cookie file), never a cookie.
- **cookies.txt import (14.4.3).** The same activity, in import mode, opens the system picker (`ACTION_OPEN_DOCUMENT`, `text/plain`, `CATEGORY_OPENABLE`). Only a `content:` URI is read, at most 1 MiB, into a byte array that is handed to `CookieJar::ParseNetscapeFile` (the desktop parser: youtube.com cookies only, expired ones dropped) and then zero-filled. No `takePersistableUriPermission`, so nothing about the file outlives the import. A file that isn't a cookies.txt (no YouTube `SAPISID`) gets a toast and the picker again.
- **Sign-out.** `DeleteLoginProfile` calls `WebProfile.wipe()` (ADR-0347): the fallback view is destroyed and `LoginActivity` finished first, then `CookieManager.removeAllCookies` + `flush`, `WebStorage.deleteAllData`, form and HTTP-auth data, `clearCache(true)`, then `app_webview/` and `cache/WebView/` are deleted (retried 20 x 250 ms like the desktop). The WebView runs inside our process, so Chromium reopens a few empty stores (GPU cache, Local Storage) right after; the self-test checks that no file of the profile still holds the session. The engine deletes `cookies.bin` itself.
- **Test pages.** Instrumented tests never load Google (ADR-0348): a debug-only responder serves made-up pages for accounts.google.com and music.youtube.com from the APK's assets, consulted only after the allowlists accept a request, and a dead proxy (127.0.0.1:9) catches anything else.

### 14.4.0 spike: does Google's sign-in work in an Android WebView? (prepared, not run)

**Status: waiting for the user.** The spike needs a person to sign in with a real Google account, which no test or agent does. Everything else is ready.

**Run it (one command, on the API 37 Google APIs emulator, never on a phone):**

```powershell
. .\tools\dev-shell-android.ps1
tools\android\login-spike.ps1 -Apk <build>\android-x64-debug\app\android\android-build\build\outputs\apk\debug\android-build-debug.apk
```

The script starts `ytm-api37` with a window (or asks you to confirm the running one has a window; `-Restart` restarts it with one), takes the shared emulator lock, installs the debug APK and runs the `LoginSpike` instrumentation. Unrecorded's real `LoginActivity` opens on Google's sign-in page in the emulator window: sign in there, including 2-step verification. You have 10 minutes (`-TimeoutSec`). `-Api 30` uses the API 30 image instead. `-Keep` keeps the session in the WebView profile afterwards (by default it is wiped).

**What it records** (`build/login-spike/spike-report.txt`, no cookie values): signed in or not; the session's cookie **names**; the WebView version and its default user agent; whether Google answered `disallowed_useragent`; the hosts the allowlists blocked on the way (a host Google needs that we block shows up here). The session is never stored in `cookies.bin`.

**What to decide from it:**

| Result | Then |
|---|---|
| Signed in, `SAPISID` among the names, nothing important blocked | 14.4.1 stands as built. InnerTube calls from Android send the WebView's own user agent (the report's line) with these cookies (PLATFORM_ANDROID.md "User agent"); record the UA shape here |
| Signed in, but a needed host was blocked | add the host to `IsAllowedLoginNavigation` (or the request list) with a test, rerun |
| `disallowed_useragent` or a "browser not secure" page | 14.4.3 (cookies.txt) becomes the main path: the account sheet offers it first, the risk register (ROADMAP) is updated. No UA spoofing (ADR-0258) |
| 2-step verification or a passkey prompt can't finish in the WebView | as above, and note which factor failed |

Note: the API 30 emulator image's WebView is 83 (2020) and it has no Play Store to update it. Google may refuse a WebView that old, so a failure on `-Api 30` alone says little; API 37's WebView is current.

## Open questions / to fill in during implementation

- Exact cookie set needed for a working session (record the minimum after recon).
- How often SAPISID rotates and how we detect a stale `cookies.bin` before a 401.
- ~~Brand account switching: is `X-Goog-AuthUser` enough, or is `onBehalfOfUser` in the context also needed?~~ Both: AuthUser picks the Google account, `onBehalfOfUser` (plus `X-Goog-PageId`) the brand account. Not yet exercised live against a real brand account (the recon session had none).
- What Google does when it blocks the embedded login (error page to detect, so we can offer cookie import automatically).
- Known test vector for SapisidHash (source and value).
