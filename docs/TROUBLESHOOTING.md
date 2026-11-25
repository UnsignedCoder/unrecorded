# Troubleshooting

> **When to read this:** something broke after a YouTube change (playback, parsing, login), or you just fixed one and need to log it.

**Status:** Planned (Phase 3). The first entries are expected once the stream resolver and its canary exist. Append an entry for every breakage, newest first.

## Triage

```mermaid
flowchart TD
    S["symptom"] --> K{"what fails?"}
    K -- "pages empty or fields missing" --> PD["LogParserDrift warnings<br/>→ INNERTUBE.md"]
    K -- "tracks won't play" --> C["ytm-cli resolve known id<br/>LogStream at Debug"]
    K -- "401 / signed out" --> A["LogAuth, cookies stale<br/>→ AUTH.md"]
    K -- "403 / bot check" --> B["rate limiter, PoToken<br/>→ STREAM_RESOLVER.md"]
    C --> ST{"which stage?"}
    ST -- "/player status" --> P1["playabilityStatus, client chain"]
    ST -- "base.js regex miss" --> P2["add pattern + fixture"]
    ST -- "QuickJS error" --> P3["shim / limits"]
    ST -- "SABR only" --> P4["fallback is expected"]
    ST -- "403 on fetch" --> P5["URL lifecycle, PoToken"]
    P1 & P2 & P3 & P5 --> FIX["fix + test + log entry below"]
    P4 --> FIX
    PD --> FIX
    A --> FIX
    B --> FIX
```

While a native fix is pending, users should be on the fallback player (banner shown). Confirm that first.

## Entry template

Copy this block for each incident.

```markdown
### YYYY-MM-DD: <short title>

- **Symptom:** what the user saw (page, track id, error banner).
- **Detected by:** canary / LogParserDrift / user report / LIVE_ test.
- **Evidence:**
  - `LogParserDrift`: <path that missed, renderer name>
  - `LogStream`: <stage, HTTP status, player id, client context>
  - Other categories (`LogAuth`, `LogNet`, `LogFallback`): …
  (Redacted excerpts only. Raw captures stay in `local/`.)
- **Root cause:** what YouTube changed.
- **Fix:** what we changed (parser path, regex pattern, client chain, …).
- **Tests added:** fixture name / known input-output pair.
- **Commit:** <hash> `fix(engine/…): …`
- **Fallback used meanwhile?** yes / no, for how long.
```

## Incidents

| Date | Area | Symptom | Commit |
|---|---|---|---|
| | | | |

<!-- Append detailed entries below, newest first. -->

## Open questions / to fill in during implementation

- Should the canary report results anywhere beyond the local log (e.g. a "diagnostics" settings panel)?
- How long to keep old base.js fixtures once a new pattern is added.
- A standard set of known-good track ids to check after each fix.
