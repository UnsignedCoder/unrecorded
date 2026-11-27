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

If Google blocks the embedded login, the user imports a Netscape `cookies.txt` instead. It lands in the same `CredentialStore`.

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
- [ ] 1.7.3 Brand account and AuthUser switching
- [ ] 1.8.1 `ytm-cli whoami` prints the name and `premium: true`

## Security rules

- Log under `LogAuth`, but never the cookie values, the hash input or the `Authorization` header.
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

## Open questions / to fill in during implementation

- Exact cookie set needed for a working session (record the minimum after recon).
- How often SAPISID rotates and how we detect a stale `cookies.bin` before a 401.
- Brand account switching: is `X-Goog-AuthUser` enough, or is `onBehalfOfUser` in the context also needed?
- What Google does when it blocks the embedded login (error page to detect, so we can offer cookie import automatically).
- Known test vector for SapisidHash (source and value).
