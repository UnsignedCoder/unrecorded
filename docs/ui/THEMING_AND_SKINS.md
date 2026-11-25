# Theming and skins

> **When to read this:** touching theme tokens, `.ytmtheme` import, the theme editor, skin folders, the skin API or hot reload.

**Status:** Planned (Phase 6)

## Two tiers of customisation

```mermaid
flowchart TD
    subgraph T1["Tier 1: theme tokens, data only"]
        BI["built-ins<br/>Default Dark, AMOLED,<br/>Nord, Catppuccin Mocha"]
        IMP[".ytmtheme import"] --> AL{"allowlisted<br/>tokens only?"}
        AL -- no --> REJ["drop unknown keys"]
        AL -- yes --> TM
        BI --> TM["ThemeManager"]
        ED["theme editor<br/>live preview"] --> TM
        TM --> TS["Theme singleton"]
    end
    subgraph T2["Tier 2: QML skins, code"]
        SF["%APPDATA%\ytm-desktop\skins\name\<br/>skin.json + QML"] --> WARN["warn on install"]
        WARN --> SM["SkinManager<br/>per-component override"]
        SM --> NAM["QQmlNetworkAccessManagerFactory<br/>blocks all network"]
    end
    TS --> UI["QML UI"]
    SM --> UI
```

## Hot reload

```mermaid
sequenceDiagram
    autonumber
    participant FS as Skin file
    participant W as QFileSystemWatcher
    participant SM as SkinManager
    participant E as QQmlEngine
    FS->>W: file changed
    W->>SM: notify
    SM->>E: clearComponentCache
    SM->>E: reload affected components
    E-->>SM: loaded, or error shown and default kept
```

## Design decisions

- **Theme tokens** cover colours, typography, spacing, radii and motion durations. The doc's `.ytmtheme` format is imported with **allowlisted tokens only** (doc §5.3 security rule). Anything outside the allowlist is ignored.
- **Skins are code**, so installing one shows a warning. Skin QML has **no network access** (`QQmlNetworkAccessManagerFactory` blocks it).
- Skins live in `%APPDATA%\ytm-desktop\skins\<name>\` with a `skin.json` manifest and QML files that override the default skin component by component.
- A documented **skin API** lists which bridge objects and components are exposed.
- Built-in themes ship as `app/resources/themes/*.json`.

## Token allowlist

| Group | Tokens |
|---|---|
| Colours | |
| Typography | |
| Spacing | |
| Radii | |
| Motion | |

## Skin API

| Exposed object / component | Purpose |
|---|---|
| | |

## Tasks (from the plan)

- [ ] 6.4.1 `Theme` singleton from theme JSON
- [ ] 6.6.1 Built-in themes
- [ ] 6.6.2 `.ytmtheme` import with allowlist
- [ ] 6.6.3 In-app theme editor with live preview
- [ ] 6.7.1 Skin folders and `skin.json` manifest
- [ ] 6.7.2 Documented skin API
- [ ] 6.7.3 Hot reload
- [ ] 6.7.4 Skin security: install warning, network blocked

**Exit M6:** themes switch live and editing a skin QML file hot-reloads.

## Open questions / to fill in during implementation

- Value validation per token (colour formats, numeric ranges).
- `skin.json` manifest schema and versioning against the skin API.
- Can a skin import arbitrary QML modules, or only an allowlisted set?
- What else a skin could reach besides the network (file access through `XMLHttpRequest` on `file://`, `Qt.openUrlExternally`) and how to block it.
