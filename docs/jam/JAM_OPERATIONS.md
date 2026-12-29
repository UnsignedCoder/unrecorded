# Jam operations

> **When to read this:** deploying the Jam server, changing feature flags, metrics, dashboards or alerts, or running load and chaos tests.

**Status:** Phase 10 single-node image and deploy guide ready (10.9, 2026-11-26). Phase 11 (2026-11-27): dev compose stack, production overlay, routing and draining, metrics, dashboard, alerts, flags, canary procedure, load and chaos results below. **Production (2026-11-28): two single-node servers on AWS, Europe and US, built into the app** (see "Production: AWS"), with email and Windows alerts (see "Monitoring and alerts").

## Production: AWS (live since 2026-11-28)

```mermaid
flowchart LR
    APP["Unrecorded app<br/>Settings: Jam server = Auto<br/>(GET /meta x2 each, fastest wins)"]
    APP -- "wss / https :443" --> EUIP
    APP -- "wss / https :443" --> USIP
    subgraph EU["eu-west-1 (Ireland)"]
        EUIP(["Elastic IP 52.19.60.1"]) --> EUSG{{"SG unrecorded-jam<br/>in: tcp 443<br/>out: tcp 443"}}
        EUSG --> EUC["caddy 2.11.9<br/>TLS, LE IP cert"]
        EUC -- "jam-int (internal)" --> EUJ["unrecorded-jam 0.4.0<br/>single node"]
    end
    subgraph US["us-east-1 (N. Virginia)"]
        USIP(["Elastic IP 34.224.92.182"]) --> USSG{{"SG unrecorded-jam<br/>in: tcp 443<br/>out: tcp 443"}}
        USSG --> USC["caddy 2.11.9<br/>TLS, LE IP cert"]
        USC -- "jam-int (internal)" --> USJ["unrecorded-jam 0.4.0<br/>single node"]
    end
    S3[("S3 unrecorded-jam-deploy-…<br/>eu-west-1, private, SSE-S3,<br/>objects expire after 7 days")] -. "image parts + setup.sh<br/>(role: read this bucket only)" .-> EUJ & USJ
    SSM["SSM Run Command /<br/>Session Manager"] -. "admin, no SSH" .-> EU & US
    LE["Let's Encrypt<br/>shortlived profile"] -. "TLS-ALPN-01 on 443" .-> EUC & USC
```

Two independent single-node servers (the Phase 10 process: orchestrator and gateway in one, in-memory state), one per region. Rooms live on the server that created them; the app finds a friend's room on either one (ADR-0186). Nothing else from Phase 11 runs here.

| | Europe | United States |
|---|---|---|
| Server URL (built into the app) | `https://52.19.60.1` (`wss://52.19.60.1/v1/rooms/{id}/ws`) | `https://34.224.92.182` (`wss://34.224.92.182/...`) |
| Setting id | `eu-1` | `us-1` |
| Instance | `i-0420117da5eee7cc5` (`unrecorded-jam-eu-1`), eu-west-1a | `i-038923100cf4e809f` (`unrecorded-jam-us-1`) |
| Type, OS | t3.micro (2 vCPU burstable, 1 GiB), Amazon Linux 2023 x86_64 | same |
| Disk | 8 GiB gp3, encrypted (aws/ebs) | same |
| Security group | `sg-0521e432707138606` | `sg-04102df0dc7ffb657` |
| Measured from Lagos (TCP connect, median of 10) | 128 ms | 200 ms |

Account-wide pieces: the IAM role and instance profile `unrecorded-jam-node` (`AmazonSSMManagedInstanceCore` plus an inline policy allowing `s3:GetObject` and `s3:ListBucket` on the deploy bucket only) and the bucket `unrecorded-jam-deploy-<account-id>` in eu-west-1 (the digits in the name are a typo of the account id; bucket names are only names). No key pair, no IAM user, no access key.

**Why x86 and not Graviton (t4g):** the arm64 image crashed under QEMU on the build laptop inside Node's WebAssembly TypeScript stripper (`ERR_INTERNAL_ASSERTION: memory access out of bounds`), so it couldn't be verified before shipping. Real Graviton hardware almost certainly runs it, but t3.micro runs the amd64 image whose test stage passed natively, for about $1.50 a month more per server. Revisit with a native arm64 test run.

### Monthly cost (on-demand, before credits or free tier)

| Item | eu-west-1 | us-east-1 |
|---|---|---|
| t3.micro, 730 h | $8.32 ($0.0114/h) | $7.59 ($0.0104/h) |
| Public IPv4 (the Elastic IP, in use) | $3.65 ($0.005/h) | $3.65 |
| 8 GiB gp3 | $0.70 | $0.64 |
| Data out to the internet | $0: control messages only (no audio), far under the 100 GB/month free allowance | $0 |
| S3 (61 MB, expires after 7 days), SSM, Let's Encrypt | under $0.01 | |
| **Total** | **about $12.70** | **about $11.90** |

About **$25 a month** for both, which account credits cover first. Stopping an instance stops the instance charge but not the Elastic IP's; deleting a server means terminating the instance **and** releasing its Elastic IP.

### How a node is set up

```mermaid
sequenceDiagram
    autonumber
    participant UD as user data (first boot)
    participant S3 as deploy bucket
    participant N as setup.sh
    participant D as Docker
    participant C as caddy
    participant LE as Let's Encrypt
    UD->>S3: get setup.sh, check its SHA-256 (pinned in user data)
    UD->>N: run with JAM_PUBLIC_IP, IMAGE_TAG, IMAGE_SHA256, ...
    N->>N: dnf: docker; daily OS update timer (latest AL2023 release, security only, ADR-0237); sshd off
    N->>S3: get jam.part0..7
    N->>N: reassemble, check IMAGE_SHA256, else stop
    N->>D: docker load; pull caddy by digest
    N->>N: wait until IMDS public-ipv4 = the Elastic IP
    N->>D: run jam (internal network only) and caddy (443 published)
    C->>LE: order IP certificate (profile shortlived, TLS-ALPN-01 only)
    LE->>C: validates on 443, issues a 160-hour certificate
    Note over C,LE: renewed automatically about every 2-3 days (ARI-aware)
```

Files: [`server/jam/deploy/aws/setup.sh`](../../server/jam/deploy/aws/setup.sh) (idempotent: first boot and every update) and [`user-data.sh`](../../server/jam/deploy/aws/user-data.sh) (template: fill in `@ELASTIC_IP@`, `@REGION_NAME@`, `@DEPLOY_BUCKET@` and `@DEPLOY_BUCKET_REGION@` (your private deploy bucket, e.g. `unrecorded-jam-deploy-<account-id>`), `@IMAGE_SHA256@` and `@SETUP_SHA256@` before launching). setup.sh saves its inputs to `/etc/unrecorded-jam/node.env`, so an update only names what changes.

| Container | Hardening |
|---|---|
| `jam` (`unrecorded-jam:0.4.0` since the 2026-11-28 Connect rollout, tarball SHA-256 `9cb0a4d2…c73984`; first deployed as 0.2.0, `573c26dd…09b722c`) | uid/gid 10001 (`--user`; since ADR-0237, not Caddy's 1000), `--read-only`, `--cap-drop ALL`, `no-new-privileges`, 256 MiB (no swap), 100 pids, 1.5 CPUs, restart unless-stopped; network `jam-int` is `--internal`: no published port, no route out; `JAM_TRUST_PROXY=1` (Caddy replaces client `X-Forwarded-For` with the peer address) |
| `caddy` (`caddy:2.11.9-alpine@sha256:003a9780…26836f0`) | user 1000, `--read-only` (tmpfs `/tmp`, state in `/var/lib/unrecorded-jam/caddy`), `--cap-drop ALL`, `no-new-privileges`, 128 MiB, 100 pids; admin API off; HTTP challenge and redirects off (port 80 never opens); `default_sni` = the IP, since clients send no SNI for an IP; logs at WARN (no access log) |
| Host | Docker log rotation (10 MB x 3), `icc` off, `live-restore`; IMDSv2 required with hop limit 1 (containers can't reach the metadata service: checked); only 443 listens publicly (checked with `ss`); sshd disabled; SSM agent for administration; daily OS updates (below) |

**OS updates (ADR-0237).** AL2023 locks `dnf` to the release the AMI was built from, and security fixes ship only in newer releases ([AWS: Manage package and operating system updates in AL2023](https://docs.aws.amazon.com/linux/al2023/ug/managing-repos-os-updates.html), [Deterministic upgrades](https://docs.aws.amazon.com/linux/al2023/ug/deterministic-upgrades.html)). So `dnf-automatic`, which we used until ADR-0237, installed nothing. setup.sh now disables `dnf-automatic.timer` and installs `unrecorded-jam-os-update.timer`. It runs daily at 03:00 UTC on eu-1 and 09:00 UTC on us-1 (up to 30 minutes later), so an update reaches one node hours before the other. By default (`JAM_OS_UPDATES=security`, saved in `node.env`) it runs `dnf -y --refresh upgrade --releasever=latest --security`. With `JAM_OS_UPDATES=all` it installs every update in the latest release, which is what AWS recommends and also moves the release lock. Security-only installs only packages that have an advisory in the latest release's metadata: a release whose advisories are missing (2023.8.20250721 was one) is not picked up. A node gets the timer only when setup.sh runs on it again after ADR-0237. It never reboots: each run ends with the output of `dnf needs-restarting -r` in the journal. A Docker package update restarts the daemon, and `live-restore` keeps the containers running. To check a node: `systemctl list-timers unrecorded-jam-os-update.timer`, `journalctl -u unrecorded-jam-os-update.service -n 30`, `rpm -q system-release`. After a kernel update, reboot at a quiet hour through SSM (`dnf needs-restarting -r`, then `reboot`). The containers restart by themselves.

### Updating the server

1. Build and test: `docker build -f server/jam/Dockerfile --target test .`, then `docker build -f server/jam/Dockerfile -t unrecorded-jam:<version> .`.
2. `docker save unrecorded-jam:<version> | gzip -9 > jam-<version>-amd64.tar.gz`, note its SHA-256, `split -b 9000000 -d -a 1 jam-<version>-amd64.tar.gz jam.part` (the console upload path we use takes files under 10 MB).
3. Upload `jam.part*` (and `setup.sh` if it changed) to the bucket (S3 console, eu-west-1). Objects expire 7 days later, which is fine: a node only reads the bucket while it updates.
4. For each instance, SSM Run Command, `AWS-RunShellScript`, no S3 output:

   ```bash
   set -euo pipefail  # without pipefail the pipe's status is tail's, and Run Command reports a failed setup as Success
   export IMAGE_TAG=unrecorded-jam:<version> IMAGE_SHA256=<sha256>
   aws s3 cp s3://unrecorded-jam-deploy-<account-id>/setup.sh /opt/unrecorded-jam/setup.sh --region eu-west-1 --only-show-errors
   echo "<setup.sh sha256>  /opt/unrecorded-jam/setup.sh" | sha256sum -c
   bash /opt/unrecorded-jam/setup.sh 2>&1 | tee -a /var/log/unrecorded-jam-setup.log | tail -4
   ```

   The container restart ends the rooms on that server (in-memory state); clients see the Jam end and can start a new one. Update one region at a time, at a quiet hour.
5. Check: `curl https://<ip>/meta` and a `ytm-cli jam-client --server <ip-url>` pair (below). Since ADR-0190 the output must say `server-trust verified key <fingerprint> tls-bound`, and a run with `--server-key <any other key>` must end with "Couldn't verify the Jam server".

Look at a node: SSM Session Manager (browser shell) or Run Command with `docker ps`, `docker logs --tail 50 jam`, `docker logs --tail 50 caddy`, `tail /var/log/unrecorded-jam-setup.log`. Restarting only Caddy (`docker restart caddy`) keeps the rooms: clients reconnect within seconds.


**Rollout 0.4.0, Unrecorded Connect (2026-11-28 18:40 UTC):** image `unrecorded-jam:0.4.0` (tarball SHA-256 `9cb0a4d2…c73984`, setup.sh `cfdad4c8…c9ab`), same 8 parts over the old ones, SSM Run Command on eu-1 (18:40:11 to 18:40:18 UTC), checked, then us-1 (18:43:19 to 18:43:28). Both report `server_version 0.4.0`; `/connect/` answers 200 with the CSP header; `ytm-cli jam-client` on each prints `server-trust verified … tls-bound` and a wrong `--server-key` ends with "Couldn't verify the Jam server"; `ytm-cli connect-client --server eu-1 --pair` printed a pairing code. Identity keys unchanged (the pinned ones). Includes the own-code review fixes (ADR-0230: denylist cap, relay byte budget). The Docker build context now includes `server/jam/web/**` (it was excluded, so the first build failed).

**Unrecorded Connect (deployed 2026-11-28, 0.4.0).** The same image serves Connect: `/v1/connect/ws` and the phone remote at `https://<ip>/connect/` (the Dockerfile copies `server/jam/web/connect`). `setup.sh` now passes `JAM_CONNECT_ORIGIN=https://$JAM_PUBLIC_IP`. Deploy as any update (build, upload, re-run `setup.sh` through SSM); installed apps up to Engine API v17 never use the new path. Afterwards: `curl -sI https://<ip>/connect/` shows the `Content-Security-Policy` header, and `ytm-cli connect-client --server eu-1 --pair` prints a code. See docs/jam/CONNECT.md, "Deploying".

### Server identity keys (ADR-0190)

```mermaid
flowchart LR
    subgraph NODE["each node, /etc/unrecorded-jam/identity (root only, encrypted EBS)"]
        CUR["current.pem<br/>root:10001 0440"] -- "bind mount, read-only" --> J["jam container, uid 10001<br/>signs proofs"]
        NEXT["next.pem<br/>root 0400<br/>never mounted"]
        CADDY["caddy storage, uid 1000 only<br/>(certificates and their keys)"] -- "jam-cert-sync (root):<br/>openssl x509 copies, no keys" --> COPIES["jam-tls-certs<br/>root, 0444, read-only mount"]
        COPIES -- "leaf SHA-256s" --> J
    end
    SETUP["setup.sh<br/>(openssl genpkey, first run)"] --> CUR & NEXT
    SETUP -- "public halves only:<br/>jam-server-keys current=... next=..." --> SSM["SSM Run Command output"]
    SSM --> PIN["engine/*/Jam/JamServers<br/>Keys = {current, next}"]
    J -- "server_proof / server-auth" --> APP["app: verifies against the pins"]
```

Each server has its own Ed25519 identity key, so an address that ever changes hands (a released Elastic IP, for example) can't impersonate it even with a valid certificate (JAM_PROTOCOL.md, "Server authentication").

- **Where it is made and lives.** `setup.sh` makes two keys on the node on its first run (`openssl genpkey -algorithm ed25519`): `current.pem` and `next.pem` in `/etc/unrecorded-jam/identity/` (directory root-only, 0700, on the encrypted root volume). `current.pem` is bind-mounted read-only into the Jam container at `/run/jam-identity/server-key.pem` (`JAM_SERVER_KEY_FILE`; `root:10001 0440`, readable by the container's uid 10001 through the mount only, since the directories above it are root-only). `next.pem` is never mounted: a compromise of the internet-facing container can't reach it. Neither private key is ever in the repository, the app, the logs (the server logs only the public fingerprint), the S3 bucket, an EBS snapshot we make, or the dev PC.
- **Public keys.** Every full `setup.sh` run prints `[jam-setup] jam-server-keys server=<id> current=<base64url> next=<base64url>`; `bash /opt/unrecorded-jam/setup.sh --print-keys` prints it alone (SSM Run Command). Those two values go into `JamBuiltinServer::Keys` (current, next). The proofs list the certificate the node serves (`JAM_TLS_CERT_DIR=/run/jam-tls-certs`). Since ADR-0237 that folder is not Caddy's storage, which also holds the certificates' private keys. It is `/var/lib/unrecorded-jam/jam-tls-certs`: root copies only the certificates there (`openssl x509` output, 0444) whenever Caddy's site folder changes (`unrecorded-jam-cert-sync.path`) and once a minute (`unrecorded-jam-cert-sync.timer`). The server rescans every 30 s. To check: `journalctl -u unrecorded-jam-cert-sync.service -n 10`, `find /var/lib/unrecorded-jam/jam-tls-certs -type f`, `docker exec jam ls -R /run/jam-tls-certs` (only `.crt` files).
- **Health.** The in-node health check counts the node as up only if `POST /v1/server-auth` answers with the certificate it is serving in its list (`jam_up=1 signed=1` in the journal). A node that lost its key or doesn't have a copy of the certificate Caddy serves is refused by every installed app, so `service-down` alarms on it like any other outage.

**Deployed keys** (made on the nodes 2026-11-28 01:44 / 01:46 UTC, pinned in `JamServers.cpp`; public values only; fingerprint = first 16 hex digits of SHA-256 of the raw key, as the app and the server log show it):

| Server | Current (signs) | Next (on the host, unused) |
|---|---|---|
| `eu-1` | `9P0fePnVzYZjHViekHxLpZblsXl2qcULCUxjvKOxgWA` (`bd33 3305 50d4 4d73`) | `_dEzWMrnGmbofHSVA_3BKa1QutyX3Umy6GfmNBIsWzw` (`677c 6067 5137 6aaf`) |
| `us-1` | `k5SV8BerRGDRJ9KxQtAoDZGTHzd_qSWJFoCkAOVyTCs` (`526c 3b5d e3de 7428`) | `Lcd7pUqWDB8XCee68yPwGEnYjiZeEbkocEkrsXbHMsk` (`4845 a21f 7fde 8f55`) |

**Rollout (2026-11-28):** image `unrecorded-jam:0.3.0` (tarball SHA-256 `85a4ecc3…59d300`, setup.sh `ec7a25b7…a1c696`), uploaded over the old `jam.part0..7` (same key `jam`, same part count), then SSM Run Command on eu-1 (01:44:30 to 01:44:47 UTC) and, after checking it, us-1 (01:46:40 to 01:46:59). The containers were down for about a second each: a 1.5 s `/meta` poll from the dev PC never saw a failure, and none of the 12 alarms changed state. Both nodes log `server.identity` with `tls_certs: 1`; the health check reports `jam_up=1 signed=1`. Known slip: this build's `/meta` still says `server_version: "0.2.0"` (the version string was bumped in source only afterwards; the next deploy reports 0.3.0).

**Rotation (planned, or after a suspected leak of the container).**

1. Through SSM: `bash /opt/unrecorded-jam/setup.sh --rotate-key`. It shreds `current.pem`, moves `next.pem` into its place, makes a new `next.pem`, restarts the containers (rooms on that node end) and prints the new pair.
2. Installed apps keep working at once: they pinned the old next key, which is now current.
3. Ship an app update that pins the new pair (current = the old next, next = the new one). Until that update reaches people, the node has no spare.

**Losing a node's disk** (instance terminated with its volume, volume failure): both keys are gone and can't be rebuilt, so installed apps refuse that server ("Couldn't verify the Jam server…"). Nothing is sent to it, and Auto and joins fall through to the other region, so the Jam keeps working on one server. Recovery: a new instance on the same Elastic IP, `setup.sh` makes new keys, and an app update pins them. We deliberately keep **no offline copy** of either private key: for a solo developer without an HSM, a copy on a laptop or in a password manager is easier to steal than a key on an SSM-only instance with no SSH, and the second region already covers the outage. The rule that makes this bearable: **never terminate a Jam instance or release its Elastic IP** while app builds that pin it are in use (termination protection on both instances is cheap insurance).

### Verified: server authentication (2026-11-28, from Lagos, ADR-0190)

| Check | Result |
|---|---|
| Signed pre-flight, by hand (Node, from the PC) | `POST /v1/server-auth` on both: 200, server id right, key = the pinned current key, signature valid over our nonce, and the certificate the PC was served (EU `1909e88e…`, US `6afc684a…`) is in `tls_cert_sha256` |
| `ytm-cli jam-client --server eu-1` / `us-1` (temp `YTM_DESKTOP_HOME`, built-in pins) | host: `server-trust verified key bd33 3305 50d4 4d73 tls-bound` (EU), `… 526c 3b5d e3de 7428 tls-bound` (US); a guest with `--server auto` joined each (for the US room it verified EU, got 404, verified US, joined), in sync (drift 0 to 48 ms) |
| `--server auto --create` | measured, created on EU, verified |
| Wrong pinned key (`--server-key` with another key) on each server | `ended Couldn't verify the Jam server. It may have moved or been replaced, so nothing was sent.` before CreateRoom |

### Verified (2026-11-28, from Lagos)

| Check | Result |
|---|---|
| TLS | Both serve a Let's Encrypt certificate (issuer YE2) with the IP as its only SAN, 160 hours, TLS 1.3; accepted by .NET `SslStream`, curl/Schannel and OpenSSL; WinHTTP (the app's transport) connects |
| `GET /meta` over https | `"service":"unrecorded-jam","server_version":"0.2.0"` on both |
| Edge | `POST /v1/rooms` with `Origin: https://evil.example`: 403; ports 80 and 8787: closed; `/healthz`: 200 |
| Full flow, per server (`ytm-cli jam-client`, temp `YTM_DESKTOP_HOME`) | host creates and queues a track, two guests join, chat both ways, all three in sync (drift under 50 ms, clock RTT 118 ms EU / 200 ms US); host killed without leaving: the earliest guest becomes DJ after the 5 s grace |
| Reconnect | `docker restart caddy` during a room: both sockets closed (1001), both back in the same room 2 s later, host kept, playback open-loop for 2 s then in sync again |
| Auto | `--server auto`: measured EU 137 ms, US 199 ms; a create went to EU; a join for a room on US asked EU (404) then US and joined |
| Node audit (SSM) | image SHA-256 checked before load; both containers read-only, non-root, no capabilities, no-new-privileges; jam only on the internal network; IMDS unreachable from containers, IMDSv1 refused (401); only 443 listening; Docker socket root:docker 0660, no TCP API; `dnf-automatic.timer` active (it installed nothing, see "OS updates", ADR-0237: check `unrecorded-jam-os-update.timer` instead); logs carry ids and counts, no IP addresses |

`ytm-cli jam-client --server` takes a URL, `auto`, `eu-1` or `us-1` (same plans as the app).

### Monitoring and alerts (since 2026-11-28, ADR-0187)

```mermaid
flowchart LR
    subgraph NODE["each node (eu-1, us-1)"]
        T["systemd timer, every 5 min<br/>jam-health.sh"] -- "openssl: served cert<br/>(CA bundle, IP name, expiry)" --> C["caddy :443"]
        T -- "curl /meta via caddy" --> C
        C --> J["jam"]
        T -- "PutMetricData<br/>Unrecorded/Jam" --> CW
    end
    R53["Route 53 health checks<br/>HTTPS :443 /meta by IP<br/>3 checker regions each"] -- "every 30 s" --> C
    R53 -- "HealthCheckStatus<br/>(us-east-1)" --> CW
    EC2["EC2 status checks"] --> CW
    CW["CloudWatch alarms<br/>(5 per node + 2 Route 53)"] -- "ALARM and OK" --> SNS["SNS unrecorded-jam-alerts<br/>(one per region)"]
    CW -- "system check failed" --> REC["EC2 recover"]
    SNS -- email --> ME(["owner's inbox"])
    PC["this PC: scheduled task<br/>jam-monitor.ps1, every 5 min"] -- "TLS (normal validation) + GET /meta" --> C
    PC -- "state change" --> TOAST(["Windows toast"])
```

Two independent paths: **email from AWS** works while the PC is off; **toasts on the PC** work while the user is logged on, even if AWS email is delayed. Everything AWS-side is one CloudFormation template, [`server/jam/deploy/aws/alerts.yaml`](../../server/jam/deploy/aws/alerts.yaml), deployed as stack `unrecorded-jam-alerts` in both regions (us-east-1 with `Global=yes`, which adds the Route 53 checks and the IAM permission). The in-node check is section 5 of `setup.sh`.

| Region | Stack | SNS topic | Other resources |
|---|---|---|---|
| us-east-1 | `unrecorded-jam-alerts` | `arn:aws:sns:us-east-1:057467549205:unrecorded-jam-alerts` | Route 53 health checks `unrecorded-jam-eu-1` (`05a21f6b-50a3-5102-09e9-5ffe2e84e726`) and `unrecorded-jam-us-1` (`31a21f6b-4d4c-5102-09ed-4f8e5b929eea`), global, inline role policy `unrecorded-jam-put-metrics` on `unrecorded-jam-node` |
| eu-west-1 | `unrecorded-jam-alerts` | `arn:aws:sns:eu-west-1:057467549205:unrecorded-jam-alerts` | |

Each topic has one email subscription to the owner's address; it only delivers after the owner clicks the link in AWS's confirmation email (one per region).

**Alarms** (all send on ALARM and on OK):

| Alarm | Region | Signal | Fires when |
|---|---|---|---|
| `unrecorded-jam-<srv>-service-down` | node's | `FILL(Unrecorded/Jam JamUp, 0)` (Minimum, 5 min) | `/meta` through Caddy fails, or no data, for 2 periods (10 min) |
| `unrecorded-jam-<srv>-cert-invalid` | node's | `FILL(CertValid, 0)` | the served certificate fails verification (chain, IP name, expiry), or no data, for 10 min |
| `unrecorded-jam-<srv>-cert-expiring` | node's | `FILL(CertDaysLeft, 0)` | under 2 days left, or no data, for 10 min |
| `unrecorded-jam-<srv>-system-check-recover` | node's | `AWS/EC2 StatusCheckFailed_System` | 2 failed minutes: **EC2 recovers the instance** (same id, IP, disk; rooms lost) and emails |
| `unrecorded-jam-<srv>-instance-check` | node's | `StatusCheckFailed_Instance` | 3 failed minutes: email (reboot it from the console) |
| `unrecorded-jam-<srv>-unreachable` | us-east-1 | `AWS/Route53 HealthCheckStatus` (Minimum, 1 min) | Route 53's checkers can't get `/meta` for 2 minutes, or no data |

`<srv>` is `eu-1` or `us-1`: 12 alarms in all. The in-node alarms evaluate `FILL(metric, 0)`: **a 5-minute period without data counts as 0**, so a dead checker, a stopped instance or a broken role alarms within the same 10 minutes (all three in-node alarms fire together in that case). `TreatMissingData: breaching` alone is not enough: CloudWatch keeps evaluating the last real points it finds in its longer evaluation range, and in the first test a checker stopped for 15 minutes raised nothing. Route 53 HTTPS checks don't validate certificates; `cert-invalid` covers that.

**Why 2 days:** certificates last 160 hours (6.7 days). Caddy renews when a third of the lifetime is left (2.2 days) at the latest, earlier when Let's Encrypt's ARI window suggests it (in practice every 2 to 3 days). Under 2 days left means a renewal is overdue, and leaves 2 days to fix it before clients refuse the server.

**When an email arrives:** `service-down` or `unreachable`: SSM Run Command `docker ps; docker logs --tail 50 jam` and `docker start jam` if it's stopped (`--restart unless-stopped` normally covers crashes). `cert-*`: `docker logs --tail 100 caddy` (ACME errors), check that outbound 443 and inbound 443 are open, `docker restart caddy` retries at once. All three in-node alarms at once: the checker or the instance is dead: `systemctl status unrecorded-jam-health.timer`, `journalctl -u unrecorded-jam-health -n 20`, or the EC2 console. `instance-check`: reboot the instance.

**In-node check by hand:** `systemctl start unrecorded-jam-health.service; journalctl -u unrecorded-jam-health -n 2 -o cat` prints `server=us-1 cert_valid=1 cert_days_left=6.579 jam_up=1`. Install or update it on a running node without touching the containers: upload `setup.sh`, then through SSM `aws s3 cp ... /opt/unrecorded-jam/setup.sh`, check its SHA-256, `bash /opt/unrecorded-jam/setup.sh --monitor-only`.

**Change the alarms:** edit `alerts.yaml`, then CloudFormation, stack `unrecorded-jam-alerts`, Update, "Replace existing template" with the file, in both regions (us-east-1 first). Parameters: `AlertEmail`, `ServerName`, `InstanceId`, `Global`, `CertDaysThreshold` (default 2).

#### Windows notifications on this PC

[`tools/jam-monitor/jam-monitor.ps1`](../../tools/jam-monitor/jam-monitor.ps1) (Windows PowerShell 5.1, no modules) opens a TLS connection to each server with normal certificate validation, reads the certificate's expiry, sends `GET /meta` on the same connection and expects the Jam JSON. It shows a toast only when a server's state changes: **down** (two failed checks in a row), **cert-invalid**, **cert-expiring** (under 2 days) or back to **up**. When Windows reports no internet, it skips the round. State: `local/jam-monitor/state.json`, log: `local/jam-monitor/monitor.log` (both gitignored).

| Command | Does |
|---|---|
| `jam-monitor.ps1 -Install` | registers the per-user scheduled task **`Unrecorded Jam monitor`**: every 5 minutes and at logon, only while the user is logged on, limited rights, hidden (`conhost --headless`, no window flash) |
| `jam-monitor.ps1 -Uninstall` | removes the task |
| `jam-monitor.ps1 -Once` | one check now, printed |
| `jam-monitor.ps1 -TestToast` | shows a sample toast |

The task points at the script in this checkout: move the repository and run `-Install` again.

#### Monthly cost

| Item | Price | Total |
|---|---|---|
| 2 Route 53 health checks on AWS endpoints, HTTPS | $0.50 basic (within the 50 free AWS-endpoint checks) + $1.00 HTTPS feature, each | about $2.00 (up to $3.00 if the basic part is charged) |
| 12 CloudWatch standard alarms | $0.10 each (10 free in the free tier) | $1.20 (or $0.20) |
| 6 custom metrics (3 per node) | $0.30 each (10 free in the free tier) | $1.80 (or $0) |
| `PutMetricData`: 2 nodes x 8,640 calls | $0.01 per 1,000 (1 M requests free) | $0.17 (or $0) |
| SNS email | first 1,000 a month free | $0 |
| **Total** | | **about $5 at list prices, about $2 with the free tier**, on top of the $25 for the servers |

#### Alert test (2026-11-28)

Times UTC. The SNS actions ran on every transition ("Successfully executed action ...:unrecorded-jam-alerts"). Emails only reach the inbox once the owner confirms the subscription.

| Test | What was done | Result (alarm state history) |
|---|---|---|
| A: service down (US) | SSM: `docker stop jam` 00:04:25 to 00:16:33; meanwhile `jam-health.sh` ran every minute against a wrong IP (`JAM_PUBLIC_IP=1.2.3.4`), so real `CertValid=0` samples were published | `us-1-unreachable` (Route 53) OK to ALARM 00:08:51, back to OK 00:20:51. `us-1-service-down` ALARM 00:10:23, OK 00:21:32. `us-1-cert-invalid` ALARM 00:10:25, OK 00:21:44. The PC monitor toasted "down" at 00:10:34 and "back to normal" at 00:20:35 |
| A, side effect: cert expiring | The wrong-IP runs also published `CertDaysLeft=0` (bug: `-verify_return_error` aborted the handshake before the certificate printed) | `us-1-cert-expiring` ALARM 00:10:02 on real values under 2, so that path is proven too. Bug fixed (setup.sh no longer passes `-verify_return_error`); a dry run on the node against a wrong IP now gives `cert_valid=0 cert_days_left=6.556`. Threshold raised to 10 days at 00:20:59 (still ALARM), then set back to 2 at 00:36 |
| B: dead checker (EU) | SSM: health timer stopped 00:03:10 to 00:18:10 | **No alarm**: with plain `TreatMissingData: breaching`, CloudWatch kept judging the last real points in its evaluation range. Fixed with `FILL(m, 0)` in all in-node alarms (both stacks updated 00:21 and 00:25) |
| B2: dead checker again, with FILL (EU) | SSM: health timer stopped 00:27:50 to 00:42:50 | `eu-1-service-down` ALARM 00:38:18, `eu-1-cert-invalid` ALARM 00:38:15 (about 10.5 minutes after the stop), both back to OK 00:43:15 after the restore; all 12 alarms OK at 00:51 |
| Windows | `-TestToast`, `-Once`, a scratch copy with a fake server (down after 2 failures, back up, invalid chain) | toasts shown; scheduled task `Unrecorded Jam monitor` ran (result 0) and toasted during test A as above |

Not triggered on purpose: `system-check-recover` (forcing it would migrate a healthy instance) and `instance-check` (needs a hung OS). Both use AWS's standard status-check metrics with the same SNS topic as the alarms above.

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
docker build -f server/jam/Dockerfile -t unrecorded-jam:0.4.0 .
docker run --rm --name jam --read-only --cap-drop ALL --security-opt no-new-privileges `
  --memory 256m --pids-limit 100 -p 127.0.0.1:8787:8787 unrecorded-jam:0.4.0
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
3. Run the container bound to localhost: `docker run -d --restart unless-stopped --name jam --read-only --cap-drop ALL --security-opt no-new-privileges --memory 256m --pids-limit 100 -e JAM_TRUST_PROXY=1 -p 127.0.0.1:8787:8787 unrecorded-jam:0.4.0`.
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

**Decided 2026-11-28:** the user chose AWS, one server in Europe and one in the US, set up from their console (above, "Production: AWS"; ADR-0184). The VPS, Fly.io and home-server options stay here for anyone running their own server (Settings, "Custom server").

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

Flags are checked at CreateRoom and at the handshake (11.7.1, ADR-0095); running rooms are never cut off. Flip them at runtime without a deploy:

```powershell
docker exec jam-redis-primary-1 sh -c 'redis-cli --tls --cacert /run/secrets/redis_tls_ca --cert /run/secrets/redis_tls_server_cert --key /run/secrets/redis_tls_server_key --no-auth-warning --user jam --pass "$(cat /run/secrets/redis_app_password)" HSET jam:flags jam_region_enabled:eu-1 0'
# back on: HSET ... 1, or DEL jam:flags to fall back to JAM_ENABLED / JAM_REGION_ENABLED
```

### Routing and draining (11.5)

```mermaid
sequenceDiagram
    autonumber
    participant D as Deploy
    participant G as Old gateway
    participant H as HAProxy
    participant N as Other gateways
    participant C as Clients on G
    D->>G: SIGTERM
    G->>G: /healthz answers 503, new upgrades get 503
    H->>G: health check fails twice (about 2 s)
    H->>H: G leaves the consistent-hash ring (only its rooms move)
    loop over JAM_DRAIN_WINDOW_MS (20 s)
        G-->>C: close 1001 "server draining", spread evenly
        C->>H: reconnect with backoff, same key
        H->>N: routed by hash of /v1/rooms/{id}
        N-->>C: welcome + state_snapshot (host keeps the seat: inside the grace period)
    end
    G->>G: disconnect messages for the rest, exit
```

`balance uri depth 3` hashes `/v1/rooms/{id}`, so a room's sockets share a gateway; when they don't (during a drain or after a crash) the room still works, because every gateway with a socket in the room subscribes to `jam:room:{id}` and seq comes from the orchestrator (ADR-0090). Orchestrators are stateless; restart them one at a time (a restart moves ~1/n of the rooms to the others, in-flight commands get `internal` and are retried by clients).

### Canary (11.7.3)

```mermaid
flowchart LR
    P["push image by digest<br/>JAM_CANARY_IMAGE"] --> U["docker compose --profile canary up -d gateway-canary"]
    U --> W5["weight 5 of 205<br/>(~2.5% of rooms; 11 = 5%)"]
    W5 --> HOLD["hold 30 min:<br/>no page, warnings flat,<br/>canary p99s within 10% of the rest"]
    HOLD -- ok --> S25["upgrade gw1 (drain), then gw2:<br/>25% steps of the fleet"]
    HOLD -- alert --> RB["weight 0, drain canary,<br/>investigate"]
    S25 --> DONE["canary weight 0, retire slot"]
```

The canary is a gateway in the same hash ring. Weights are fractions of the ring (gw1 and gw2 at 100 each): weight 11 puts about 5% of rooms on the canary.

```powershell
docker exec jam-haproxy-1 sh -c 'echo "set server gateways/gw-canary addr gateway-canary port 8787" | socat stdio /var/run/haproxy/admin.sock'
docker exec jam-haproxy-1 sh -c 'echo "set server gateways/gw-canary state ready" | socat stdio /var/run/haproxy/admin.sock'
docker exec jam-haproxy-1 sh -c 'echo "set server gateways/gw-canary weight 11" | socat stdio /var/run/haproxy/admin.sock'
```

(The HAProxy image has no socat: use `docker run --rm -v jam_haproxy_sock:...` with a pinned socat image, or edit the weight in `haproxy.cfg` and `docker kill -s HUP jam-haproxy-1`, which reloads without cutting tunnels.) Watch the Grafana board filtered to `instance=~"gateway-canary.*"` for 30 minutes. Then upgrade the regular gateways one at a time with `docker compose up -d gateway-1` (SIGTERM drains), which is the 25% step at four gateways and the 50% step at two. Orchestrators and the persist worker are stateless: roll them one at a time after the gateways. Migrations run first (`migrate` service) and must be backwards compatible with the previous image.

## Redis TLS (M11-26)

```mermaid
flowchart LR
    subgraph APP["gateways, orchestrators, persist"]
        C["our RESP client<br/>node:tls, TLS 1.2+<br/>CA check + name check,<br/>client certificate"]
    end
    C -- "1 TLS: SENTINEL get-master-addr-by-name" --> S["Sentinels :26379<br/>tls-port only, tls-auth-clients yes"]
    S -- "172.30.99.10:6379" --> C
    C -- "2 TLS: AUTH (ACL user), ROLE = master" --> R[("Redis primary :6379<br/>tls-port only")]
    R -- "TLS replication" --> RR[("replica")]
    S -- "TLS monitoring" --> R & RR
    CA["CA (dev: make-tls.ts,<br/>prod: your PKI)"] -. "issues" .-> C & S & R
```

Redis and the Sentinels listen on TLS only (`port 0`, `tls-port`), demand a client certificate from the stack's CA (`tls-auth-clients yes`) and use TLS for replication and Sentinel monitoring too (`tls-replication yes`). The app roles verify the server certificate against `JAM_REDIS_TLS_CA_FILE` and the address they dial: Sentinel hands out IP addresses, so the server certificate carries the nodes' IP SANs as well as their names (or set `JAM_REDIS_TLS_SERVERNAME` to the one name your certificate carries). ADR-0176 has the reasoning.

| Variable | Default | Meaning |
|---|---|---|
| `JAM_REDIS_TLS` | `1` with `NODE_ENV=production` (the image), else `0` | `1` = TLS to Redis; `0` = plain TCP (unit tests, one private network; logged as a warning in production) |
| `JAM_REDIS_SENTINEL_TLS` | same as `JAM_REDIS_TLS` | TLS to the Sentinels (same CA and client certificate) |
| `JAM_REDIS_TLS_CA_FILE` | Node's public roots | PEM CA bundle the server certificate must chain to (the stack's private CA) |
| `JAM_REDIS_TLS_CERT_FILE`, `JAM_REDIS_TLS_KEY_FILE` | none | client certificate and key (mTLS); both or neither, checked to match |
| `JAM_REDIS_TLS_SERVERNAME`, `JAM_REDIS_SENTINEL_TLS_SERVERNAME` | the dialled host | name the certificate must carry, also sent as SNI |
| `JAM_REDIS_TLS_INSECURE_SKIP_VERIFY` | `0` | development only: accept any certificate. **Refused at startup with `NODE_ENV=production`** |
| `JAM_REDIS_USERNAME`, `JAM_REDIS_PASSWORD` or `_FILE` | none | ACL user and password (AUTH). The password is **required** with `NODE_ENV=production` |

Every setting is validated at startup: unreadable or non-PEM files, a certificate without its key or with someone else's key, a CA file without a certificate, a TLS file while TLS is off, or a servername that isn't a DNS name stop the process with a message. Certificate or handshake failures at runtime are logged as `redis.tls_failed` (first attempt, then every 20th) while the client keeps retrying.

**Dev stack:** `node deploy/make-secrets.ts` also runs `deploy/make-tls.ts`, which writes a fresh CA, one server certificate (serverAuth + clientAuth, every Redis and Sentinel name and static address) and one client certificate for the app roles into `deploy/secrets/tls/` (gitignored, mode 0600, 30 days, renewed a week before expiry). The CA's private key is never written, so nobody can issue more certificates from those files; a renewal is a new CA, so restart the whole stack after one. `redis-cli` inside the containers needs `--tls --cacert /run/secrets/redis_tls_ca --cert /run/secrets/redis_tls_server_cert --key /run/secrets/redis_tls_server_key` (the chaos script does this).

**Production:** put your own CA and certificates in `/etc/unrecorded-jam/secrets/redis_tls/` under the same file names (`ca.crt`, `redis-server.crt`/`.key` naming every Redis and Sentinel address the clients dial, `jam-client.crt`/`.key` with clientAuth). Don't reuse the dev CA. Rotate by issuing new leaves from the same CA and restarting the roles one at a time; rotating the CA needs a bundle with both CAs in `ca.crt` during the switch.

## Observability (11.6)

```mermaid
flowchart LR
    GW["gateways :9100"] --> PR[("Prometheus 3.16<br/>scrape 5 s, 7 d")]
    OR["orchestrators :9100"] --> PR
    PW["persist :9100"] --> PR
    CL["clients: POST /drift"] --> OR
    PR --> GF["Grafana 13.2<br/>'Unrecorded Jam' board"]
    PR --> AL["19 rules:<br/>8 pages, 11 warnings"]
```

**Metrics** (`src/metrics/Metrics.ts`; every role exports the full set, label values are closed sets):

| Signal | Metrics |
|---|---|
| Traffic | `jam_ws_connections`, `jam_ws_connects_total{result}`, `jam_frames_in_total{type}`, `jam_frames_out_total{kind}`, `jam_commands_total{type,result}`, `jam_rest_requests_total{route,status}`, `jam_rooms_active`, `jam_rooms_created_total`, `jam_rooms_closed_total{reason}` |
| Latency | `jam_snapshot_seconds` (FR-11), `jam_fanout_seconds{kind}`, `jam_command_seconds{type}`, `jam_handshake_seconds`, `jam_failover_seconds`, `jam_redis_command_seconds{conn}`, `jam_lock_wait_seconds` |
| Errors | `jam_ws_closes_total{code}`, `jam_rate_limited_total{what}`, `jam_flag_refusals_total{where}`, `jam_redis_errors_total{conn,kind}`, `jam_bus_undelivered_total{topic}`, `jam_slow_readers_total` |
| Saturation | `jam_process_*` (event loop lag, heap, CPU), `jam_wab_depth{buffer}`, `jam_wab_dropped_total`, `jam_wab_replayed_total` |
| Availability | `up`, `jam_redis_up{conn}`, `jam_stale_reads_total`, `jam_lock_degraded_total`, `jam_reconstructions_total{source}`, `jam_gateways_reaped_total`, `jam_drain_closes_total`, `jam_host_changes_total{reason}` |
| Drift (11.6.4) | `jam_playhead_drift_seconds`, `jam_transition_skew_seconds` (in seconds since code review batch 4; were `jam_playhead_drift_ms` and `jam_transition_skew_ms`, so their history in Prometheus stops at the rename), `jam_drift_reports_total{result}` |
| Persistence | `jam_summaries_emitted_total`, `jam_summaries_written_total{result}`, `jam_persist_lag_seconds` |

**Dashboard:** `deploy/grafana/dashboards/jam.json` (generated by `deploy/grafana/build-dashboard.ts`), provisioned read-only: one row per golden signal (traffic, latency, errors, saturation, availability) plus playhead drift, 24 panels with SLO threshold lines. **Live** in the dev stack at http://127.0.0.1:3000 (admin password in `deploy/secrets/grafana_admin_password.txt`), checked 2026-11-27 with every target up and the rules loaded.

**Where they run for a personal deployment:** on the same host, internal networks, published on 127.0.0.1 only; reach them with `ssh -L 3000:127.0.0.1:3000 host`. Alertmanager is not part of the stack yet: rules evaluate and show in Prometheus/Grafana; wire Alertmanager (or Grafana alerting) to a phone once a host is chosen. The production AWS servers don't run this stack; their alerting is CloudWatch (see "Monitoring and alerts").

## Deploy targets

| Stage | Artifact | Notes |
|---|---|---|
| Phase 10 single node | `server/jam/Dockerfile` + the guide above (done) | **Live on AWS** (2026-11-28): `deploy/aws/` (setup script, user data), two t3.micro nodes, Caddy TLS with Let's Encrypt IP certificates (ADR-0184, ADR-0185) |
| Dev (Phase 11) | `deploy/compose.yaml` (done) | 2 gateways and 2 orchestrators (4 + 4 with `--profile scale`), persist, migrate, Redis primary + replica + 3 Sentinels, Postgres, HAProxy, Prometheus, Grafana; Toxiproxy with `--profile chaos`. Only 127.0.0.1 ports |
| Production (Phase 11) | `deploy/prod/compose.prod.yaml` + `deploy/prod/haproxy.cfg` (done, not deployed) | single host: TLS on 443 at HAProxy, images by digest from a registry, secrets from `/etc/unrecorded-jam/secrets`, canary slot. Kubernetes manifests are not written: nothing suggests the user wants a cluster for a personal Jam |

## SLOs (ADR-0097; doc §5 is not in the repository)

Measured 2026-11-27 on the dev stack (`--profile scale`: 4 gateways, 4 orchestrators, HAProxy, Redis + Sentinel) with the harness in a container on the same 16-vCPU Docker Desktop VM. 50 clients per room; per guest a reaction every ~20 s, a chat every ~2 min, a queue add every ~10 min, a drift report every 30 s (10 % of guests); per host a pulse every second, a skip every ~90 s, the queue topped up; ramp 0.6 joins per room per second; 3 to 5 minutes steady. Results: `server/jam/loadtest/results/`.

| SLO | Target | 6,000 clients (120 rooms) | 8,000 (160 rooms) | 10,000 (200 rooms) |
|---|---|---|---|---|
| S1 snapshot p99 (FR-11) | < 1,000 ms | 8 ms | 11 ms | **31 ms** |
| S2 host pulse to guests p95 | < 150 ms | 5 ms | 7 ms | 699 ms ✗ |
| S3 host pulse to guests p99 | < 300 ms | 9 ms | 16 ms | 3,698 ms ✗ |
| S4 chat fan-out p95 | < 250 ms | 7 ms | 9 ms | 860 ms ✗ |
| S5 command ack p99 | < 250 ms | 13 ms | 22 ms | 3,735 ms ✗ |
| S6 transitions before their start | ≥ 99.9 % | 100 % | 100 % | 99.47 % ✗ |
| S7 joins | ≥ 99.9 % | 100 % | 100 % | **100 %** |
| S8 unexpected disconnects | < 0.1 % | 0 | 0 | **0** |
| S9 clients with a seq gap | < 0.1 % | 0 | 0 | **0** |
| S10 internal errors | < 0.1 % | 0 | 0 | **0.03 %** |
| frames received / s, commands / s | | 15,656 / 451 | 19,932 / 585 | 25,303 / 732 |

**Verdict:** every SLO holds at **8,000 clients**. At the full **10,000** the system stays correct (everyone joins, nobody is dropped, no seq gaps, no lost state) but the latency SLOs miss because the laptop runs out of CPU: during the 10k steady state the harness used ~6.3 cores, HAProxy ~4.4 and each of the four gateways a full core, on a 16-vCPU VM that also hosts Redis, the orchestrators, Prometheus and Grafana. The orchestrators sat at ~25 % each, Redis at ~45 %. **To run the full size honestly,** put the harness on a second machine (`JAM_LT_URL=http://<stack-host>:8788`, publish the edge on the LAN) or give the stack its own host; with the harness off the box, the server side used about 8 cores at 10k, so a 12 to 16-core host should hold the SLOs with headroom. Add gateways before anything else: they are the first role to saturate (one core each at ~2,500 sockets with this traffic mix).

**After Redis TLS (M11-26, 2026-11-27):** a 2,000-client check (40 rooms, 40 s ramp, 60 s steady, 2 + 2 roles) with Redis and the Sentinels on mutual TLS met every SLO: snapshot p99 5 ms, pulse p95 4 ms / p99 7 ms, chat p95 4 ms, ack p99 9 ms, 0 disconnects, 0 seq gaps, 0 internal errors. The 6k to 10k runs above predate TLS and were not repeated.

**What the load test found and fixed** (each re-measured): orchestrators re-serialising and cloning the whole room for every command (now signature-based change detection, no clone on cache hits, skipped writes when only activity moves, reactions in a HINCRBY hash); HAProxy at 16 threads contending (8 now); a Redis command timeout misfiring under event-loop lag and dropping healthy connections (verdict deferred past the poll phase; 1.5 s in the stacks); membership heartbeats lapsing under load and reaping a live gateway (10 s TTL); a Redis AOF rewrite plus RDB snapshot stalling Redis 2 s on the Docker Desktop volume, with `/healthz` then pulling every gateway at once (no RDB, no fsync during rewrites, 10 s Redis grace for health); host pulses and reactions taking the full locked path (lock-free fast path: orchestrator CPU from a full core to ~25 % at 10k). Progression at 10k: run 1 every SLO failed (8,050 joined), run 4 (4 + 4 roles, before the fast path) joined everyone but every client resynced, final run as above.

## Chaos (11.9)

Run 2026-11-27 against the same stack, from the host (`node chaos/run.ts`). Results: `server/jam/chaos/results/*.json`.

| Scenario | What happens | Measured | Result |
|---|---|---|---|
| 11.9.1 Network blackhole during a transition | a guest's link (through Toxiproxy) stalls for 2 s in both directions exactly when the host skips | the steady guest gets the next track 815 ms before its scheduled start; the stalled guest gets it the moment the link heals (1,183 ms after the start, so the client hard-seeks), keeps its socket, converges to the same track; no host change | **PASS** |
| 11.9.2 Redis primary kill | `docker kill` of whichever Redis Sentinel calls primary, with a chat every 500 ms | Sentinel promoted the replica in 3.8 s (6.3 s on the first run); commands answered again after 7.4 s; **0 of 13 acknowledged messages lost**; 10 commands got `internal` (retry) and 4 no answer during the outage; no disconnects, no host change. **Re-run with Redis and Sentinel on mutual TLS (M11-26):** promotion 4.5 s, longest gap between acks 5.0 s, 0 of 17 acknowledged messages lost, nobody lost the host (`chaos/results/redis-kill.json`) | **PASS** |
| 11.9.3 Host force-quit | the host's TCP connection is cut without a leave | others see the host leave in 2 ms; failover after 5,007 ms (grace 5 s); the earliest guest becomes host with "You're the DJ now" and its host-only command is acknowledged | **PASS** |
| 11.9.4 Gateway kill under load | `docker kill` of the busiest of four gateways 25 s into a 2,000-client run, restarted 20 s later | 600 clients dropped, **600 of 600 back in**, reconnect p50 333 ms, p99 512 ms, all 2,000 connected at the end, 0 internal errors, snapshot p99 37 ms | **PASS** |

Chaos found three bugs, all fixed before these runs: Sentinel in TILT mode because a killed container's name stopped resolving (Redis and Sentinels now use static addresses); HAProxy retrying a dead gateway with a 3 s connect timeout until the health checks caught up (reconnect p99 over 10 s; now 1 s connect timeout, `redispatch` and `observe layer4`, p99 512 ms); the 2 s stall needing a latency toxic, not `bandwidth 0` (which Toxiproxy treats as unlimited).

## Tasks (from the plan)

- [x] 10.9 Dockerfile + deploy guide
- [x] 10.9 Host chosen by the user (AWS, eu-west-1 + us-east-1), first deploy, TLS, verification, built-in servers with Auto in the app (2026-11-28)
- [x] 11.5 Consistent-hash routing (HAProxy, ADR-0096), connection draining
- [x] 11.6 Metrics, dashboards, alerts, client drift reports
- [x] 11.7 Flags, Compose, production overlay, canary procedure (documented; not exercised on a real deploy)
- [ ] 11.8 Load test: harness done, run at 6k / 8k / 10k; **every SLO met up to 8,000 clients, latency SLOs missed at 10,000 on this laptop (CPU-bound, see above)**; full size needs a second machine for the harness
- [x] 11.9 Chaos scenarios: all four pass

**Exit M11:** every SLO is met in the load test, all four chaos scenarios pass, and dashboards are live.

## Runbook

| Alert | Likely cause | Action |
|---|---|---|
| <a id="jamgatewaysdown"></a>JamGatewaysDown (page) | all gateways crashed, or Redis unreachable at startup | `docker compose ps`; logs of a gateway; if Redis, see JamRedisDown |
| <a id="jamorchestratorsdown"></a>JamOrchestratorsDown (page) | same, orchestrators | as above; gateways hold commands up to 2 s waiting for one |
| <a id="jamredisdown"></a>JamRedisDown (page) | Sentinel failover stuck, primary and replica down | `SENTINEL get-master-addr-by-name jam` on a sentinel; start the Redis containers; buffers replay on reconnect (watch `jam_wab_depth` fall) |
| <a id="jamsnapshotslow"></a>JamSnapshotSlow (page) | orchestrator saturated, join storm after a gateway loss | CPU per role; add an orchestrator; check reconnect storms (`jam_ws_closes_total{code="4000"}`) |
| <a id="jamfanoutslow"></a>JamFanoutSlow (page) | gateway or HAProxy CPU-bound, slow Redis | CPU per container; add gateways; HAProxy `nbthread` |
| <a id="jamcommanderrors"></a>JamCommandErrors (page) | store writes failing, lease busy | orchestrator logs `orchestrator.failed`; Redis latency |
| <a id="jamdrifthigh"></a>JamDriftHigh (page) | fan-out latency, or a client release with a sync bug | compare with JamFanoutP95; if fan-out is fine, look at the client version mix |
| <a id="jambufferdropping"></a>JamBufferDropping (page) | Redis down longer than the buffer ages (15 s Bus, 60 s state) | restore Redis; clients resync on their own |
| <a id="jamfanoutp95"></a>JamFanoutP95, <a id="jamcommandslow"></a>JamCommandSlow | capacity creeping up | plan another gateway / orchestrator |
| <a id="jamfailoverslow"></a>JamFailoverSlow | timer polling starved, orchestrators busy | orchestrator event loop lag |
| <a id="jambufferbacklog"></a>JamBufferBacklog, <a id="jamdegradedreads"></a>JamDegradedReads | Redis flapping | Redis and Sentinel logs, network |
| <a id="jamreconstructions"></a>JamReconstructions | Redis lost data (restart without AOF, lagging replica promoted) | check `jam:epoch`; rooms were rebuilt, some without queues (ADR-0093) |
| <a id="jamgatewaynearcapacity"></a>JamGatewayNearCapacity | growth | add a gateway (`--profile scale` or a new service + HAProxy server line) |
| <a id="jameventlooplag"></a>JamEventLoopLag | a saturated process | CPU limits, scale out |
| <a id="jamcommandsundelivered"></a>JamCommandsUndelivered | orchestrator churn | membership: `ZRANGE jam:orchestrators 0 -1 WITHSCORES` |
| <a id="jampersistlag"></a>JamPersistLag | Postgres down, worker crash-looping | `docker compose logs persist`; entries wait in the stream and are claimed after a minute |
| <a id="jamgatewaysreaped"></a>JamGatewaysReaped | a gateway died without draining (OOM, kill) | container exit code, memory limit |

## Open questions / to fill in during implementation

- ~~Hosting choice~~: AWS, two single-node servers (ADR-0184). Open: a domain name instead of bare IPs would allow normal 90-day certificates and moving servers without an app update; arm64 (t4g) once the image is tested on real arm64.
- ~~HAProxy vs. Envoy~~: HAProxy (ADR-0096).
- ~~Where Prometheus and Grafana run~~: same host, loopback only (above). Alertmanager routing once a host exists.
- ~~SLO table and alert thresholds~~: our own reading (ADR-0097), because doc §5 and §15 are not in the repository; revisit if they resurface.
