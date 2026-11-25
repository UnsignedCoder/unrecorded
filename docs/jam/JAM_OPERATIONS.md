# Jam operations

> **When to read this:** deploying the Jam server, changing feature flags, metrics, dashboards or alerts, or running load and chaos tests.

**Status:** Planned (Phase 11). The single-node Docker deploy is Phase 10 (10.9).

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
| Phase 10 single node | Dockerfile + deploy guide | **Decision point:** ask the user where to host (VPS, Fly.io, home server) before deploying |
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

- [ ] 10.9 Dockerfile + deploy guide, host chosen by the user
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

- Hosting choice (asked at 10.9).
- HAProxy vs. Envoy.
- Where Prometheus and Grafana run for a personal deployment.
- Copy the SLO table and alert thresholds from doc §5 and §15.
