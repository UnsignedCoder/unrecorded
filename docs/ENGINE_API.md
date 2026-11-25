# Engine API

> **When to read this:** adding or changing a command or event that a UI uses, or syncing the `ui/web` branch after an API change.

**Status:** Planned (Phase 6). Frozen as v1 at milestone M6 (tag `engine-api-v1`).

## Contract shape

```mermaid
flowchart LR
    subgraph UIS["UI adapters"]
        QT["Qt EngineBridge<br/>QObject facades, models"]
        WEB["ui/web<br/>JSON-RPC 2.0 over postMessage"]
    end
    subgraph ENG["engine/ no Qt types"]
        API["EngineApi.h<br/>commands, return immediately"]
        MOD["Models.h<br/>Track, Album, Artist, ..."]
        EV["Events.h<br/>typed events"]
        BUS["EventBus"]
    end
    QT -->|commands| API
    WEB -->|"commands via web-shell"| API
    API --> BUS
    BUS --> EV
    EV -->|"queued to GUI thread"| QT
    EV -->|"pushed as JSON-RPC notifications"| WEB
```

## Command lifecycle

```mermaid
sequenceDiagram
    autonumber
    participant UI
    participant API as EngineApi
    participant POOL as TaskPool
    participant BUS as EventBus
    UI->>API: command, e.g. Play videoId, context
    API-->>UI: returns immediately, future or request id
    API->>POOL: run on worker
    POOL->>BUS: Publish event
    BUS-->>UI: event marshalled to UI thread
```

## Rules

- Public headers live in `engine/include/ytm/`: `EngineApi.h`, `Models.h`, `Events.h`. **No Qt types**, so the same contract serves Qt and `ui/web`.
- Commands never block the caller. Results come back as futures or as events.
- Models extend the doc's track schema (`video_id, title, artists[], album{}, duration_seconds, duration_label, explicit, thumbnail_url, set_video_id`) with `like_status, is_available, feedback_tokens`.
- Secrets (cookies, tokens) never cross this boundary.
- Every change is versioned and logged in the changelog below. The `ui/web` branch merges `main` after every API change, and its TypeScript client is regenerated from this API.

## Command groups

Fill in signatures as they're frozen.

| Group | Commands |
|---|---|
| Account | |
| Browse | |
| Search | |
| Playback | |
| Queue | |
| Library | |
| Mutations | |
| Lyrics | |
| Settings | |
| Jam | |

## Event catalogue

| Event | Payload | Emitted when |
|---|---|---|
| `PlaybackStateChanged` | state, position | player state machine transitions |
| `library-updated` | | LibraryCacheManager swaps in a new library |
| `PlaybackInstanceStarted` | instance_id, canonical_video_id, source_context, media_ms | A new play instance begins (each replay or repeat-one gets a new id). **Required before the 6.1 freeze** (AI_AND_MCP §5) |
| `PlaybackInstanceProgress` | instance_id, rendered_media_ms_delta | Media time actually rendered to the device (crossfade overlap counted per track; ±2% rate = media time) |
| `PlaybackInstancePaused` / `Resumed` | instance_id, reason (user, device_lost, suspend) | Counting stops or resumes |
| `PlaybackInstanceSeeked` | instance_id, from_ms, to_ms, by_user | Jam hard seeks have by_user = false |
| `PlaybackInstanceEnded` | instance_id, reason (completed, skipped, replaced, stopped, error) | The instance closes |
| `QueueChanged` | revision, change summary | Every queue mutation. `revision` backs AI optimistic concurrency |

## Tasks (from the plan)

- [ ] 6.1 Engine API freeze v1 (`EngineApi.h` + this doc), tag `engine-api-v1`
- [ ] 12.2.3 Generated TypeScript client and types for `ui/web`
- [ ] 12.4 Versioning and changelog kept current

## Changelog

| Version | Date | Change |
|---|---|---|
| v1 | | Initial freeze |

## Open questions / to fill in during implementation

- Futures vs. callbacks vs. request ids for command results (must map cleanly to JSON-RPC).
- How continuations (`fetchMore`) are expressed: cursor objects or opaque tokens.
- Versioning scheme (semver on the header, or an integer API level).
- Code generator for the TypeScript client (own tool vs. schema-driven).
