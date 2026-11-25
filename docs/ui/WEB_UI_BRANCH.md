# Web UI branch (`ui/web`)

> **When to read this:** working on the `ui/web` branch host (`web-shell/`), the JSON-RPC bridge, or the generated TypeScript client. The UI itself belongs to the collaborator.

**Status:** Planned (Phase 12). Starts after M6, runs in parallel.

## Host and bridge

```mermaid
flowchart LR
    subgraph HOST["web-shell/ C++ Win32 host"]
        ENG["ytm_engine<br/>EngineApi + EventBus"]
        RPC["JSON-RPC 2.0 bridge"]
        WV["WebView2<br/>https://app.local/"]
    end
    UI["collaborator's UI<br/>Vite + TS + CSS"] --> WV
    TSC["generated TS client<br/>+ types"] --> UI
    WV <-->|postMessage| RPC
    RPC -->|commands| ENG
    ENG -->|events as notifications| RPC
    WV -. "remote navigation blocked" .-> NET[("internet")]
```

## A call over the bridge

```mermaid
sequenceDiagram
    autonumber
    participant UI as TS UI
    participant C as TS client
    participant WV as WebView2
    participant B as RPC bridge
    participant E as Engine
    UI->>C: player.play videoId
    C->>WV: postMessage jsonrpc request, id 7
    WV->>B: WebMessageReceived
    B->>B: validate method + params
    B->>E: EngineApi call
    B-->>WV: result, id 7
    E-->>B: PlaybackStateChanged
    B-->>WV: notification
    WV-->>UI: event
```

## Who owns what

| Mine (scaffold only) | Collaborator's |
|---|---|
| `web-shell/` Win32 host with WebView2 showing **only local UI assets** (virtual host `https://app.local/`, no remote navigation) | All UI pages |
| JSON-RPC 2.0 bridge over `postMessage` | CSS theming with `.ytmtheme` CSS variables (allowlist, doc §5.3) |
| Generated TypeScript client and types | |
| Vite + TS project seeded from the `legacy-electron` React/Tailwind scaffold | |

The Qt pages are the parity checklist.

## Sync policy

- Branch `ui/web` from `main` at `engine-api-v1`.
- Merge `main` into `ui/web` after every engine-API change.
- API changes are versioned with a changelog in `ENGINE_API.md`; regenerate the TS client on each.

## Security rules

- The WebView2 only serves local assets from the virtual host. Remote navigation is blocked.
- The bridge validates every incoming message (method allowlist, param shapes). Messages are untrusted data.
- Secrets never cross the bridge.

## Tasks (from the plan)

- [ ] 12.1 Branch `ui/web` from `engine-api-v1`
- [ ] 12.2.1 `web-shell/` host
- [ ] 12.2.2 JSON-RPC 2.0 bridge
- [ ] 12.2.3 Generated TS client and types
- [ ] 12.2.4 Vite + TS project from `legacy-electron`
- [ ] 12.2.5 This doc
- [ ] 12.4 Sync policy in practice

## Open questions / to fill in during implementation

- Generator input: parse `EngineApi.h`, or keep a schema that both sides generate from?
- Dev loop: does web-shell point at the Vite dev server in debug builds, and how is that kept out of release?
- CSP for the local assets.
- Back-pressure for high-rate events (position updates) over `postMessage`.
