# Cache and encryption

> **When to read this:** touching the audio, thumbnail or lyrics caches, the `.ytmc` file format, eviction, offline pins or offline mode.

**Status:** Implemented on `phase/05-library`, hardened in the M6 security pass (keyed file names, video id bound into the AAD, orphan sweep, atomic key/inventory writes, thumbnail trimming). As-built details: ADR-0015 (format v1), ADR-0023 (v2), `engine/Public/Cache`.

## Cache write and read

```mermaid
flowchart TD
    RF["RangeFetcher chunk"] --> ENC["Encrypt per 64 KiB chunk<br/>AES-256-GCM via CNG<br/>AAD = header, index, last, videoId"]
    PF["AoT prefetch<br/>next 2-3 queue tracks"] --> ENC
    PIN["Pinned download<br/>playlist / album"] --> ENC
    ENC --> TMP["name.ytmc.tmp<br/>flush, MoveFileEx WRITE_THROUGH"]
    TMP --> F[("cache/audio/<br/>hex HMAC-SHA256(NameKey, videoId).ytmc")]
    F --> INV["inventory.bin<br/>sealed JSON, AAD inventory.v2"]
    INV --> LRU{"over size limit?"}
    LRU -- yes --> EV["evict LRU<br/>pinned exempt"]
    F --> DEC["decrypt-on-read stream<br/>chunk 0 authenticated at open"]
    DEC --> DECODER["Decoder<br/>plaintext never on disk"]
```

## Key handling

```mermaid
flowchart LR
    RNG["BCryptGenRandom<br/>32 bytes, status checked"] --> DP["SecretProtector<br/>DPAPI (user) + TPM wrap (machine)<br/>ADR-0140"]
    DP --> KF["audio_cache_key.bin<br/>AtomicFileWriter, link-safe (ADR-0141)"]
    KF --> K["cache key in memory"]
    K --> GCM["AES-256-GCM<br/>file chunks + inventory"]
    K --> NK["NameKey = HMAC-SHA256(key,<br/>ytm-desktop.cache.name.v1)"]
    NK --> NAME["file name = hex HMAC(NameKey, videoId)"]
```

## Startup

```mermaid
flowchart TD
    S["AudioCacheManager::Create"] --> KEY{"key unseals?"}
    KEY -- no --> WIPE["new key; delete every .ytmc + inventory"]
    KEY -- yes --> INV{"inventory format"}
    INV -- v2 --> LOAD["load rows whose file exists"]
    INV -- "v1 (empty AAD, bare array)" --> MIG["pinned: decrypt v1, re-seal as v2 under the HMAC name<br/>unpinned: drop (only cache)"]
    WIPE --> SW
    LOAD --> SW["sweep: delete every .tmp and every .ytmc<br/>the inventory doesn't reference"]
    MIG --> SW
    SW --> TRIM["evict to MaxBytes"] --> SAVE["save inventory v2"]
```

## Design decisions

- **File format v2** (`EncryptedFile.h`): 28-byte header (`YTMC`, version 2, chunk size, plaintext size, 8-byte random nonce prefix), then 64 KiB plaintext chunks, each `ciphertext || 16B tag`. Nonce = prefix || chunk index. AAD = header || index || is_last || u16 len || **videoId**. The header carries the magic and version, so the AAD pins the format too. Reordered chunks, transplanted chunks, truncation, extension, and **a file renamed or copied onto another track's name** all fail authentication. `EncryptedByteSource::Open` authenticates chunk 0 immediately, so a swapped file is rejected (and dropped from the inventory) before playback starts.
- **Naming:** `hex(HMAC-SHA256(NameKey, videoId)).ytmc`, where NameKey = HMAC-SHA256(cache key, `"ytm-desktop.cache.name.v1"`). v1 used `SHA256(videoId)`, which let anyone with file access check whether a given track was cached by hashing its id. NameKey is derived from the DPAPI-protected key, so without the user's DPAPI context the names reveal nothing.
- **Key:** random 32-byte key (BCryptGenRandom, whose status is checked: a failed RNG is a `CryptoError`, never zero bytes) protected by `SecretProtector`: DPAPI (user bound) plus, when the PC has a TPM, an AES-GCM layer whose key is wrapped by a non-exportable TPM key (machine bound; ADR-0140). A DPAPI-only key from an older build is re-wrapped in place on the next start; the key bytes don't change, so cached and downloaded files stay readable. A TPM that fails transiently makes the cache unavailable for that run (it is never a reason to make a new key); a TPM key that no longer exists (TPM cleared, another machine) means a new key and an empty cache, downloads included. Written with `AtomicFileWriter`: a fresh temp file (`CREATE_NEW`, no-follow), `FlushFileBuffers`, a rename by handle over the target, flush again (link-safe, ADR-0141). A torn key would silently wipe the cache on the next start.
- **Inventory:** `inventory.bin` = nonce || AES-GCM(`{"format":2,"entries":[{v,b,t,p,i,l?}]}`), AAD `ytm-desktop.inventory.v2`, written atomically. Every row is type-checked on load.
- **Migration (v1 to v2):** a v1 inventory (empty AAD, bare array) is recognised at startup. Pinned rows are decrypted from the old SHA256 name (plaintext in memory only, wiped after) and re-sealed as v2 under the HMAC name. Unpinned rows are dropped and re-fetched on the next play, which keeps a 2 GB cache from stalling startup. Files that can't be mapped to an inventory row are deleted by the sweep.
- **Orphan sweep:** at every start, every `*.tmp` (crash mid-write) and every `*.ytmc` the inventory doesn't reference is deleted. Other files in the folder are left alone.
- **Decrypt-on-read:** cached audio streams into the decoder and is never written to disk as plaintext.
- **Eviction:** LRU to a size limit, after every Store, when a download is released and at startup (the limit may have been lowered while the app was closed). The limit (Settings > Storage) applies to the cache only: pinned offline downloads are never evicted and don't count toward it, so they can't push played songs out (ADR-0240). Settings shows the cache and the downloads as two separate sizes.
- **Loudness:** each row keeps YouTube's `loudnessDb` for the track (`l`, finite and within ±100 dB), so a cached or downloaded play is normalised like a streamed one. Rows stored before this have none and play without normalisation until they are cached again.
- **Offline downloads** (`OfflineDownloader`, API v3, plan 7.7.1): "Download" on a playlist or album queues its tracks on one worker thread. Each track that is already cached is just pinned; others are fetched whole through `DownloadStream` (sequential, so a long playlist never becomes a burst), stored and pinned. Signed out it refuses (ADR-0017: signed-out streams stop after about a minute), and each failure is counted in `Events::DownloadProgressChanged`. Unpinning leaves the file as ordinary cache for LRU to evict later.
- **Resume (ADR-0354):** a download writes every 256 KiB to `<name>.part` as its own sealed record. The next attempt resolves the stream again and compares format, total size and `lmt` with the sealed header: the same file continues after the last record that authenticates, anything else starts over. The finished track goes through `Store` as before, then the partial file is deleted.

```mermaid
flowchart LR
    R["Resolve the stream"] --> C{"Header matches<br/>itag, size, lmt?"}
    C -->|no| N["Start over"]
    C -->|yes| V["Authenticate the records,<br/>cut off at the first bad one"]
    V --> G["Fetch from there"]
    N --> G
    G -->|"each 256 KiB"| P["Append a sealed record"]
    P --> G
    G -->|complete| S["Store .ytmc, pin,<br/>delete .part"]
```

- **The queue and titles** are in the sealed inventory (title, artists, cover URL per download; the unfinished queue in order), so both survive a restart and neither is readable on disk. The startup sweep deletes partial files without a queued track.
- **ThumbnailCache:** disk + memory LRU, size variants through URL params (`=w544-h544`), host allowlist. Disk files are written atomically. At construction, `.tmp` leftovers are deleted and the disk is trimmed to its cap. After that, every insert adds to a running total and trims again once the total passes the cap. A file trimmed between lookup and read is re-fetched rather than served empty.
- **LyricsCache:** stores provider results with source attribution (see `LYRICS.md`).

## Page cache (Engine API v14, ADR-0181)

```mermaid
flowchart LR
    B["Browse / GetCharts<br/>first page, engine worker"] -->|"Put(key, page, now, epoch)"| PC["PageCache<br/>memory map, 24 pages"]
    PC -->|"WriteFileAtomic, serialised"| F[("cache/pages&lt;suffix&gt;.json<br/>version 1, newest first, ≤ 3 MB")]
    F -->|"Rebind: Create + every identity switch"| V{"size, depth 16, version,<br/>entry shape, bounds"}
    V -- valid --> PC
    V -- anything else --> MISS["empty cache (a miss)"]
    PC -->|"GetCachedPage"| UI["ShelfPageModel<br/>render now, revalidate if > 3 min"]
    SO["sign-in / sign-out"] -->|"Clear: memory + file"| PC
```

Not encrypted: it holds what the pages showed (titles, art URLs, ids, continuation tokens, the tracks' feedback tokens: the same class of data as `metadata.json`), no cookies or session values. Per identity like the library (`<suffix>` from ADR-0173), cleared with the session, bounded (24 pages, 768 KB a page, 3 MB a file) and validated on load as untrusted input (`PageCache::Parse`: anything unexpected drops the whole file). A reply that started before a switch is dropped by the epoch check, so one account's page never lands in another's file. Search results are not cached on disk; albums and artists have their own file (below).

**Artwork URLs stay put (ADR-0213).** Thumbnails on disk are keyed by the full (sized) URL. A refresh that brings the same picture under a new URL (i.ytimg.com re-signs per fetch; Google hosts vary the size option) is stored with the URL stored before (`ArtworkIdentity::KeepShown`), so the next start finds its artwork in the thumbnail cache. A signed i.ytimg.com URL is kept only while `ThumbnailCache::Holds` its picture; otherwise the fresh one is stored, so an expired signature is never pinned. The key itself stays the full URL: on i.ytimg.com the query also carries the size (`sqp` encodes 60, 120, 226 or 544 px), so keying by the path alone would serve a 60 px picture where 544 px was asked for.

## Album and artist cache (Engine API v19, ADR-0211)

```mermaid
flowchart LR
    GA["GetAlbum / GetArtist<br/>engine worker, RateLimiter"] -->|"PutAlbum / PutArtist(value, now, epoch)"| DC["DetailPageCache<br/>48 albums, 24 artists"]
    SUB["SetSubscribed succeeded"] -->|"PatchArtistSubscribed"| DC
    DC -->|"WriteFileAtomic, serialised"| F[("cache/details&lt;suffix&gt;.json<br/>version 1, newest first, ≤ 4 MB")]
    F -->|"Create (after pages.json) + every switch"| V{"size, depth 16, version,<br/>entry shape, bounds"}
    V -- valid --> DC
    V -- anything else --> MISS["empty (a miss)"]
    DC -->|"GetCachedAlbum"| CS["CollectionStore<br/>album page at once"]
    DC -->|"GetCachedArtist"| AP["ArtistPageModel<br/>artist page at once"]
    SO["sign-in / sign-out"] -->|"Clear: memory + file"| DC
```

The album and artist pages the user opened, so they open from disk after a restart with no skeleton and refresh in the background like Home (stale-while-revalidate, a keyed diff, `docs/ui/QT_UI.md`). A separate file from `pages<suffix>.json`, so Home's startup read stays as small as it was; it is read on the same worker right after it. Same rules as the page cache: per identity, cleared with the session, rebound on a switch with the memory copy dropped, epoch-checked writes, atomic and serialised. **Bounds:** 48 albums and 24 artists (least recently fetched out), 512 KB an entry, 4 MB a file, 1000 tracks an album, 40 shelves a page, 400 items a shelf, ids up to 256 bytes. **Untrusted on load:** `DetailPageCache::Parse` refuses the whole file for anything but the exact shape, and every field is read type-checked (`AlbumFromJson`, `ArtistFromJson`). Entries hold what the pages showed (titles, art URLs, ids, the tracks' feedback tokens, the subscribe button's params), no cookies or session values. A subscribe made in the app is patched into the cached artist, keeping its stamp.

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

- [x] 5.5 Encryption (CNG GCM, DPAPI key, file format, ADR-0015)
- [x] 5.6.1 File naming (now `HMAC-SHA256(NameKey, videoId).ytmc`, ADR-0023)
- [x] 5.6.2 AoT prefetch of the next 2-3 tracks
- [x] 5.6.3 Played-song cache
- [x] 5.6.4 LRU eviction + inventory
- [x] 5.6.5 Pinned offline downloads, exempt from eviction
- [x] 5.6.6 Decrypt-on-read streaming
- [x] 5.7 Offline mode: network detection, library from `metadata.json`, uncached tracks greyed
- [x] 5.8 ThumbnailCache
- [x] M6 hardening: keyed names, id-bound AAD, v1 migration, orphan sweep, atomic key/inventory writes, checked RNG, thumbnail trimming

**Exit M5:** with the network disconnected, the app browses the library and plays cached and pinned tracks.

## Open questions

- Default cache size limit (currently 2 GiB, `EngineOptions::AudioCacheBytes`).
- Whether to also migrate unpinned v1 entries in the background instead of dropping them (only matters for users upgrading from a pre-M6 build).
