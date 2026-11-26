# Cache and encryption

> **When to read this:** touching the audio, thumbnail or lyrics caches, the `.ytmc` file format, eviction, offline pins or offline mode.

**Status:** Core implemented on `phase/05-library` (see ROADMAP Phase 5 for what remains). As-built details: ADR-0015 (cache format), `engine/Public/{Library,Cache,Queue,History}`.

## Cache write and read

```mermaid
flowchart TD
    RF["RangeFetcher chunk"] --> ENC["Encrypt<br/>AES-256-GCM via CNG"]
    PF["AoT prefetch<br/>next 2â€“3 queue tracks"] --> ENC
    PIN["Pinned download<br/>playlist / album"] --> ENC
    ENC --> F[("cache/audio/<br/>SHA256 videoId .ytmc")]
    F --> INV["inventory JSON"]
    INV --> LRU{"over size limit?"}
    LRU -- yes --> EV["evict LRU<br/>pinned exempt"]
    F --> DEC["decrypt-on-read stream"]
    DEC --> DECODER["Decoder AVIO<br/>plaintext never on disk"]
```

## Key handling

```mermaid
flowchart LR
    RNG["random 32-byte key"] --> DP["DPAPI protect<br/>machine + user bound"]
    SALT["install_salt.bin<br/>per installation"] --> K
    DP --> K["key in memory"]
    K --> GCM["AES-256-GCM"]
    GCM --> FMT["[12B nonce][ciphertext][16B tag]"]
```

## Design decisions

- **File format:** `[12B nonce][ciphertext][16B tag]`, AES-256-GCM through Windows CNG.
- **Key:** random 32-byte key protected by DPAPI (machine + user bound), plus a per-installation salt.
- **ADR:** this deviates from the doc's CBC + PBKDF2(machine id). GCM adds tamper detection; DPAPI gives stronger binding with less code. The intent-barrier disclaimer stays.
- **Naming:** `SHA256(videoId).ytmc`.
- **Decrypt-on-read:** cached audio streams into the decoder and is never written to disk as plaintext.
- **Eviction:** LRU to a size limit, tracked in an inventory JSON. Pinned offline downloads are exempt.
- **ThumbnailCache:** disk + memory LRU, size variants through URL params (`=w544-h544`).
- **LyricsCache:** stores provider results with source attribution (see `LYRICS.md`).

## Offline mode

```mermaid
stateDiagram-v2
    [*] --> Online
    Online --> Offline: network lost
    Offline --> Online: network back
    state Offline {
        [*] --> Browse
        Browse: library from metadata.json
        Browse --> Play: cached or pinned track
        Browse --> Greyed: uncached track
    }
```

## Tasks (from the plan)

- [ ] 5.5 Encryption (CNG GCM, DPAPI key, salt, file format, ADR)
- [ ] 5.6.1 `SHA256(videoId).ytmc` naming
- [ ] 5.6.2 AoT prefetch of the next 2â€“3 tracks
- [ ] 5.6.3 Played-song cache
- [ ] 5.6.4 LRU eviction + inventory JSON
- [ ] 5.6.5 Pinned offline downloads, exempt from eviction
- [ ] 5.6.6 Decrypt-on-read streaming
- [ ] 5.7 Offline mode: network detection, library from `metadata.json`, uncached tracks greyed
- [ ] 5.8 ThumbnailCache

**Exit M5:** with the network disconnected, the app browses the library and plays cached and pinned tracks.

## Open questions / to fill in during implementation

- Chunking inside a `.ytmc`: one GCM message per file, or per-chunk framing so seeks and partial files work?
- Default cache size limit.
- How to detect network state on Windows (NLM API vs. failed requests).
- Inventory JSON schema and how it recovers from a crash mid-write.
