# Jam operations

> **When to read this:** deploying the Jam server, changing feature flags, metrics, dashboards or alerts, or running load and chaos tests.

**Status:** Phase 10 single-node image and deploy guide ready (10.9, 2026-11-26). **Not deployed: waiting for the user to choose where it runs** (see "Decision point" below). Everything else here is Phase 11.

## Single-node deploy (Phase 10, 10.9)

```mermaid
flowchart LR
    APP["Unrecorded app<br/>wss://jam.example/..."] -- "TLS 443" --> PX["reverse proxy<br/>Caddy / Fly edge / tunnel<br/>TLS, HTTP/1.1 upgrade"]
    PX -- "plain HTTP 8787<br/>private network only" --> J["unrecorded-jam container<br/>node 26 LTS, uid 1000,<br/>read-only, no capabilities"]
    J -. "GET /healthz" .-> HC["Docker HEALTHCHECK"]
```

The server speaks plain HTTP and WebSocket on port 8787 and **must sit behind TLS**: clients only accept `https://` / `wss://` server URLs (ADR-0033), and join tokens, host tokens and participant tokens travel in frames and headers. It keeps everything in memory, so a restart ends every room (clients see `room_closed` or a dropped socket and the UI offers to start again). It needs no secrets, no database and no outbound network access.

### The image

```powershell
# from the repository root
docker build -f server/jam/Dockerfile --target test .        # typecheck + all tests on Node 26 LTS
docker build -f server/jam/Dockerfile -t unrecorded-jam:0.1.0 .
docker run --rm --name jam --read-only --cap-drop ALL --security-opt no-new-privileges `
  --memory 256m --pids-limit 100 -p 127.0.0.1:8787:8787 unrecorded-jam:0.1.0
curl http://127.0.0.1:8787/meta
```

| Property | Value |
|---|---|
| Base | `node:26.13.1-alpine3.23` pinned by digest `sha256:39d8c143…5bfa39f` (Node 26 Active LTS; 25 is end of life, ADR-0067) |
| Contents | `server/jam/src`, `node_modules` with `ws` only (`npm ci --omit=dev --ignore-scripts`), `protocol/jam/schemas`. npm, npx, yarn and corepack are deleted from the runtime layer |
| User | `node` (uid 1000); every file is owned by root and read-only to it |
| Filesystem | runs with `--read-only` (nothing is written; logs go to stdout) |
| Health | `HEALTHCHECK` calls `/healthz` with Node's own `fetch` |
| Size | about 63 MB compressed |
| Secrets | none in the image or the environment |
| Verified | 2026-11-26: the `test` stage passed 74/74 on Node 26.13.1; a local container (`--read-only --cap-drop ALL`) served a full create, join, queue, play, chat and ping flow and refused a foreign `Origin` |

**Updating the base:** look up the new digest for the tag (`docker buildx imagetools inspect node:26.x.y-alpine3.23`), change `NODE_IMAGE` in the Dockerfile, run the `test` target, and record it in DEPENDENCIES.md.

### Environment

`JAM_HOST` and `JAM_PORT` are set in the image (`0.0.0.0:8787`). For a deploy, set at most:

| Variable | When |
|---|---|
| `JAM_TRUST_PROXY=1` | only when every request reaches the container through your proxy, which **appends** `X-Forwarded-For` (Caddy, Fly). Without it, every client shares the proxy's IP and the per-IP limits bite everyone at once; with it but no proxy, clients can pick their own IP |
| `JAM_ALLOWED_ORIGINS` | only when a web page must connect (the Connect PWA, 10.10.6). Leave it empty for the desktop app |
| `JAM_LOG_LEVEL` | `warn` on small hosts |

### Option A: a small VPS (Hetzner, OVH, DigitalOcean, …)

1. A Debian or Ubuntu LTS VM (1 vCPU / 1 GB is plenty for Phase 10), unattended security upgrades on, SSH keys only, a firewall allowing 22 (better: only from your IP or over Tailscale), 80 and 443.
2. Install Docker Engine from Docker's apt repository, then build or `docker load` the image.
3. Run the container bound to localhost: `docker run -d --restart unless-stopped --name jam --read-only --cap-drop ALL --security-opt no-new-privileges --memory 256m --pids-limit 100 -e JAM_TRUST_PROXY=1 -p 127.0.0.1:8787:8787 unrecorded-jam:0.1.0`.
4. Caddy in front, with automatic HTTPS (Let's Encrypt): a `Caddyfile` of `jam.example.com { reverse_proxy 127.0.0.1:8787 }`. Caddy passes WebSocket upgrades and appends `X-Forwarded-For`.
5. Point a DNS A/AAAA record at the VM, then set the server URL in Unrecorded's settings to `https://jam.example.com`.

**Trade-offs:** a fixed monthly cost (a few euros), full control, and you patch the OS yourself.

### Option B: Fly.io

1. `fly launch --no-deploy` in `server/jam` with the Dockerfile; set `build.dockerfile = "Dockerfile"` and the build context to the repository root (or build locally and `fly deploy --image`).
2. In `fly.toml`: `internal_port = 8787`, `force_https = true`, one machine (`min_machines_running = 1`, **`auto_stop_machines = "off"`**: rooms live in memory, and a stopped machine ends them), a `[[http_service.checks]]` on `GET /healthz`, and `JAM_TRUST_PROXY = "1"` (Fly's edge appends `X-Forwarded-For`; `Fly-Client-IP` is not used).
3. `fly deploy`, then use `https://<app>.fly.dev` (or a custom domain with `fly certs add`).
4. **Exactly one machine:** a second one would split rooms between two memories until Phase 11 adds Redis.

**Trade-offs:** no OS to patch, TLS handled, a free or near-free tier for one small machine; less control, and the provider sees traffic metadata.

### Option C: a home server

1. Any always-on machine with Docker (a NAS, a mini PC, a Raspberry Pi 4 or 5: the image is multi-arch).
2. Run the container as in option A, bound to `127.0.0.1`.
3. Expose it **without opening a router port**, through either:
   - **Cloudflare Tunnel** (`cloudflared`): a public `https://jam.example.com` with TLS at Cloudflare; WebSockets work. Set `JAM_TRUST_PROXY=1` (cloudflared appends `X-Forwarded-For`). Cloudflare sees the traffic, which is TLS-terminated at its edge.
   - **Tailscale Funnel** (`tailscale funnel 8787`): a public `https://<machine>.<tailnet>.ts.net`; TLS ends on your machine.
   - **Tailscale only** (no public URL): friends must be on your tailnet. The most private option, and the least convenient.
4. If you do forward a port instead, put Caddy in front (option A, step 4) and keep the machine's OS updated; the Jam server should never face the internet without TLS.

**Trade-offs:** free and private, but tied to your uptime and upload bandwidth (tiny for the Jam: control messages only, no audio), and your home IP is exposed if you forward ports.

### After deploying (any option)

- `curl https://<host>/meta` returns `"service":"unrecorded-jam"`; `curl -H "Origin: https://evil.example" -X POST https://<host>/v1/rooms` returns 403.
- Check the WebSocket path works through the proxy (the app's Jam page, or `ytm-cli jam-client` once 10.8.1 lands).
- Logs are JSON lines on stdout; they hold ids, counts and codes, never tokens, keys, names or chat.

### Decision point (10.9)

**Waiting for the user:** choose VPS, Fly.io or a home server (and the domain name, if any). Nothing has been deployed. Once chosen, the remaining work is the provider-specific file (`Caddyfile`, `fly.toml` or the tunnel config), a first deploy, the checks above, and recording the server URL as the app's default.

## Rollout

```mermaid
flowchart LR
    B["build image"] --> F{"flags<br/>jam_enabled,<br/>jam_region_enabled"}
    F --> C5["canary 5%"]
    C5 --> H["30-minute hold<br/>watch alerts"]
    H -- healthy --> S["25% steps"]
    H -- alert --> RB["roll back"]
    S --> ALL["100%"]
```

Flags are checked at CreateRoom and at the handshake. Deploys drain connections; the load balancer routes by consistent hash on `session_id` (HAProxy `balance uri` / hash-type consistent, or Envoy ring-hash).

## Observability

```mermaid
flowchart LR
    GW["gateways"] --> PC["prom-client<br/>every doc §15 metric"]
    OR["orchestrators"] --> PC
    CL["clients report drift<br/>+ applied timestamps"] --> PC
    PC --> PR[("Prometheus")]
    PR --> GF["Grafana<br/>five golden signals<br/>+ playhead drift"]
    PR --> AL["alert rules<br/>pages + warnings, per doc"]
```

## Deploy targets

| Stage | Artifact | Notes |
|---|---|---|
| Phase 10 single node | `server/jam/Dockerfile` + the guide above (done) | **Decision point, open:** the user picks VPS, Fly.io or a home server before anything is deployed |
| Dev (Phase 11) | Docker Compose | gateway, orchestrator, Redis, Postgres |
| Production (Phase 11) | production manifests | |

## Load and chaos tests

- **Load:** TS WebSocket harness, **10,000 clients across 200 rooms**, staggered joins, realistic queue, reaction and chat rates, asserting the doc §5 SLO table.
- **Chaos** (Toxiproxy + scripts): network blackhole during a transition, Redis primary kill, host force-quit, gateway kill under load.

## SLOs (doc §5)

| SLO | Target | Last measured |
|---|---|---|
| | | |

## Tasks (from the plan)

- [x] 10.9 Dockerfile + deploy guide
- [ ] 10.9 Host chosen by the user, then the first deploy (**waiting for the user**)
- [ ] 11.5 Consistent-hash routing, connection draining
- [ ] 11.6 Metrics, dashboards, alerts, client drift reports
- [ ] 11.7 Flags, Compose, manifests, canary rollout
- [ ] 11.8 Load test
- [ ] 11.9 Chaos scenarios

**Exit M11:** every doc §5 SLO is met in the load test, all four chaos scenarios pass, and dashboards are live.

## Runbook

| Alert | Likely cause | Action |
|---|---|---|
| | | |

## Open questions / to fill in during implementation

- Hosting choice (asked at 10.9; options and trade-offs above).
- HAProxy vs. Envoy.
- Where Prometheus and Grafana run for a personal deployment.
- Copy the SLO table and alert thresholds from doc §5 and §15.
