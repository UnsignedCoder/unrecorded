#!/bin/bash
# Unrecorded Jam: single-node server on one EC2 instance (Amazon Linux 2023), ADR-0184/0178.
#
# Run as root by the instance's user data (first boot) and again through SSM Run Command for an
# update. Idempotent. Everything comes from the environment the caller sets (first run), or from
# /etc/unrecorded-jam/node.env, which the first run writes (later runs: set only what changes,
# usually IMAGE_TAG and IMAGE_SHA256):
#
#   JAM_PUBLIC_IP     the instance's Elastic IP (the certificate's subject and the wss:// host)
#   JAM_REGION_NAME   eu-1 / us-1 (log label only)
#   BUCKET, BUCKET_REGION   the private deploy bucket
#   IMAGE_KEY         S3 prefix of the image parts (".../jam.part0" ... ".../jam.partN")
#   IMAGE_SHA256      SHA-256 of the reassembled jam-<version>-amd64.tar.gz (checked before docker load)
#   IMAGE_TAG         unrecorded-jam:<version> inside that tarball
#
# `setup.sh --monitor-only` installs or updates only the health check (section 5) and leaves
# Docker and the containers alone, so the rooms on the node keep running.
# `setup.sh --print-keys` prints the server's public identity keys and changes nothing.
# `setup.sh --rotate-key` promotes the next identity key to current, makes a new next key, then
# runs the full setup (the container restarts with the new key). See JAM_OPERATIONS.md,
# "Server identity keys" (ADR-0190).
#
# Layout: Caddy (TLS on 443, Let's Encrypt IP certificate, shortlived profile, TLS-ALPN-01 only)
# reverse-proxies to the Jam container over an internal Docker network; the Jam container has no
# published port and no route out. Port 80 and 22 stay closed (security group), and sshd is off:
# administration is SSM only.
set -euo pipefail
umask 077

MODE=full
ROTATE=0
case "${1:-}" in
    --monitor-only) MODE=monitor ;;
    --print-keys) MODE=keys ;;
    --rotate-key) ROTATE=1 ;;
esac

# ---- Server identity keys (ADR-0190) ----
# Two Ed25519 keys made here, on the node, never anywhere else: current.pem signs (mounted
# read-only into the Jam container, which can read it as uid 1000) and next.pem waits on the
# host (root only, never mounted), pinned in the app beside current so a rotation doesn't break
# installed apps. The directory is root-only on the encrypted EBS volume. Only the public halves
# leave the node: printed below, fetched through SSM, pinned in engine/*/Jam/JamServers.
ID_DIR=/etc/unrecorded-jam/identity
make_key() {
    [ -s "$1" ] && return 0
    openssl genpkey -algorithm ed25519 -out "$1.tmp" 2>/dev/null
    chmod 0400 "$1.tmp"
    mv -f "$1.tmp" "$1"
}
public_key() {
    # Raw 32-byte public key, base64url without padding (what the app pins).
    openssl pkey -in "$1" -pubout -outform DER 2>/dev/null | tail -c 32 | base64 -w0 | tr '+/' '-_' | tr -d '='
}
print_keys() {
    echo "[jam-setup] jam-server-keys server=${JAM_REGION_NAME:-?} current=$(public_key "$ID_DIR/current.pem") next=$(public_key "$ID_DIR/next.pem")"
}
ensure_keys() {
    install -d -m 0700 -o root -g root /etc/unrecorded-jam "$ID_DIR"
    if [ "$ROTATE" = 1 ] && [ -s "$ID_DIR/current.pem" ] && [ -s "$ID_DIR/next.pem" ]; then
        echo "[jam-setup] rotating the identity key: next becomes current, a new next is made"
        shred -u "$ID_DIR/current.pem" 2>/dev/null || rm -f "$ID_DIR/current.pem"
        mv -f "$ID_DIR/next.pem" "$ID_DIR/current.pem"
    fi
    make_key "$ID_DIR/current.pem"
    make_key "$ID_DIR/next.pem"
    # current: readable by the container's user (uid/gid 1000) through the bind mount only, since
    # the directories above it are root-only; next: root only.
    chown root:1000 "$ID_DIR/current.pem"
    chmod 0440 "$ID_DIR/current.pem"
    chown root:root "$ID_DIR/next.pem"
    chmod 0400 "$ID_DIR/next.pem"
}

NODE_ENV_FILE=/etc/unrecorded-jam/node.env
if [ -f "$NODE_ENV_FILE" ]; then
    # Values from the caller win over the saved ones.
    while IFS='=' read -r K V; do
        [ -n "$K" ] && [ -z "${!K:-}" ] && export "$K=$V"
    done < "$NODE_ENV_FILE"
fi
: "${JAM_PUBLIC_IP:?}" "${JAM_REGION_NAME:?}" "${BUCKET:?}" "${BUCKET_REGION:?}" "${IMAGE_KEY:?}" "${IMAGE_SHA256:?}" "${IMAGE_TAG:?}"

# Caddy 2.11.9 official image (Docker Official Images), index digest, checked in DEPENDENCIES.md.
CADDY_IMAGE="caddy:2.11.9-alpine@sha256:003a97808e781aa9f7e75cc2f43d34d461099031faf5e20faefb9f61126836f0"
STATE=/var/lib/unrecorded-jam
log() { echo "[jam-setup] $*"; }

install -d -m 0700 /etc/unrecorded-jam
for K in JAM_PUBLIC_IP JAM_REGION_NAME BUCKET BUCKET_REGION IMAGE_KEY IMAGE_SHA256 IMAGE_TAG; do
    echo "$K=${!K}"
done > "$NODE_ENV_FILE"

# ---- 5. Health check: certificate and service, published to CloudWatch (ADR-0187) ----
# A systemd timer runs jam-health.sh every 5 minutes. It reads the certificate Caddy actually
# serves on 443 (chain against the system CA bundle, the IP as the name, expiry) and asks /meta
# through Caddy, then publishes Unrecorded/Jam CertDaysLeft, CertValid and JamUp with the
# dimension Server=<eu-1|us-1>. The alarms (deploy/aws/alerts.yaml) treat missing data as
# breaching, so a dead checker or a dead instance alarms too. The instance role may call
# cloudwatch:PutMetricData for that namespace only. Defined here, called in section 5 below
# (or right away with --monitor-only).
install_monitor() {
    install -d -m 0755 /usr/local/libexec/unrecorded-jam
    cat > /usr/local/libexec/unrecorded-jam/jam-health.sh <<'HEALTH_SCRIPT'
#!/bin/bash
# Unrecorded Jam health check (installed by setup.sh; JAM_OPERATIONS.md "Monitoring and alerts").
# JAM_PUBLIC_IP and JAM_REGION_NAME come from the systemd unit. Publishes three metrics per run.
set -uo pipefail
: "${JAM_PUBLIC_IP:?}" "${JAM_REGION_NAME:?}"
CA=/etc/pki/tls/certs/ca-bundle.crt
IMDS=http://169.254.169.254/latest
TOKEN=$(curl -sf -m 5 -X PUT -H 'X-aws-ec2-metadata-token-ttl-seconds: 60' "$IMDS/api/token") || exit 1
REGION=$(curl -sf -m 5 -H "X-aws-ec2-metadata-token: $TOKEN" "$IMDS/meta-data/placement/region") || exit 1

# The certificate a client gets: no SNI (clients connect by IP), verified the way a client
# verifies it (system CA bundle, the IP must be in the certificate, not expired). No
# -verify_return_error: that aborts the handshake before the certificate is printed, and the
# days left must still be reported for an invalid certificate (the verdict is the return code).
OUT=$(timeout 20 openssl s_client -connect 127.0.0.1:443 -noservername -CAfile "$CA" \
      -verify_ip "$JAM_PUBLIC_IP" </dev/null 2>&1)
PEM=$(printf '%s\n' "$OUT" | openssl x509 2>/dev/null)
VALID=0
DAYS=0
if [ -n "$PEM" ]; then
    END=$(printf '%s\n' "$PEM" | openssl x509 -noout -enddate | cut -d= -f2)
    DAYS=$(awk -v e="$(date -d "$END" +%s)" -v n="$(date +%s)" \
           'BEGIN { d = (e - n) / 86400; if (d < 0) d = 0; printf "%.3f", d }')
    if printf '%s\n' "$OUT" | grep -q 'Verify return code: 0 (ok)' \
       && printf '%s\n' "$PEM" | openssl x509 -noout -checkend 0 >/dev/null; then
        VALID=1
    fi
fi

# The service through Caddy, by the public name (the certificate is CertValid's job, hence -k).
# Up means /meta answers AND the server signs /v1/server-auth with the certificate it serves in
# its list (ADR-0190): if the Jam container can't read Caddy's certificates, installed apps refuse
# the server, so that counts as down.
UP=0
META=$(curl -sk -m 10 --connect-to "$JAM_PUBLIC_IP:443:127.0.0.1:443" "https://$JAM_PUBLIC_IP/meta" || true)
case "$META" in *'"service":"unrecorded-jam"'*) UP=1 ;; esac
BOUND=0
if [ "$UP" = 1 ] && [ -n "$PEM" ]; then
    SERVED=$(printf '%s\n' "$PEM" | openssl x509 -outform DER 2>/dev/null | sha256sum | cut -d' ' -f1)
    NONCE=$(head -c 32 /dev/urandom | base64 -w0 | tr '+/' '-_' | tr -d '=')
    AUTH=$(curl -sk -m 10 --connect-to "$JAM_PUBLIC_IP:443:127.0.0.1:443" -X POST -H 'Content-Type: application/json' \
           -d "{\"nonce\":\"$NONCE\"}" "https://$JAM_PUBLIC_IP/v1/server-auth" || true)
    case "$AUTH" in *"\"$SERVED\""*) BOUND=1 ;; esac
    [ "$BOUND" = 1 ] || UP=0
fi

DIM="[{\"Name\":\"Server\",\"Value\":\"$JAM_REGION_NAME\"}]"
DATA="[{\"MetricName\":\"CertDaysLeft\",\"Dimensions\":$DIM,\"Value\":$DAYS,\"Unit\":\"None\"},"
DATA+="{\"MetricName\":\"CertValid\",\"Dimensions\":$DIM,\"Value\":$VALID,\"Unit\":\"Count\"},"
DATA+="{\"MetricName\":\"JamUp\",\"Dimensions\":$DIM,\"Value\":$UP,\"Unit\":\"Count\"}]"
echo "server=$JAM_REGION_NAME cert_valid=$VALID cert_days_left=$DAYS jam_up=$UP signed=$BOUND"
aws cloudwatch put-metric-data --region "$REGION" --namespace Unrecorded/Jam --metric-data "$DATA"
HEALTH_SCRIPT
    chmod 0755 /usr/local/libexec/unrecorded-jam/jam-health.sh

    cat > /etc/systemd/system/unrecorded-jam-health.service <<UNIT
[Unit]
Description=Unrecorded Jam health check (certificate, /meta) to CloudWatch
After=network-online.target docker.service

[Service]
Type=oneshot
ExecStart=/usr/local/libexec/unrecorded-jam/jam-health.sh
Environment=JAM_PUBLIC_IP=$JAM_PUBLIC_IP JAM_REGION_NAME=$JAM_REGION_NAME HOME=/tmp
TimeoutStartSec=60
DynamicUser=yes
PrivateTmp=yes
ProtectSystem=strict
ProtectHome=yes
NoNewPrivileges=yes
CapabilityBoundingSet=
RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX
UNIT
    cat > /etc/systemd/system/unrecorded-jam-health.timer <<'UNIT'
[Unit]
Description=Unrecorded Jam health check every 5 minutes

[Timer]
OnCalendar=*:0/5:20
AccuracySec=5s

[Install]
WantedBy=timers.target
UNIT
    chmod 0644 /etc/systemd/system/unrecorded-jam-health.service /etc/systemd/system/unrecorded-jam-health.timer
    systemctl daemon-reload
    systemctl enable --now unrecorded-jam-health.timer >/dev/null
    log "health check timer installed (Unrecorded/Jam, Server=$JAM_REGION_NAME)"
}

if [ "$MODE" = keys ]; then
    print_keys
    exit 0
fi

if [ "$MODE" = monitor ]; then
    install_monitor
    systemctl start unrecorded-jam-health.service || true
    journalctl -u unrecorded-jam-health.service -n 4 --no-pager -o cat
    exit 0
fi

# ---- 1. OS: Docker from the Amazon Linux repo, automatic security updates, log rotation ----
if ! command -v docker >/dev/null; then
    log "installing docker and dnf-automatic"
    dnf install -y -q docker dnf-automatic
fi
mkdir -p /etc/docker
cat > /etc/docker/daemon.json <<'EOF'
{
  "log-driver": "json-file",
  "log-opts": { "max-size": "10m", "max-file": "3" },
  "live-restore": true,
  "no-new-privileges": true,
  "icc": false
}
EOF
systemctl enable docker >/dev/null
systemctl restart docker
sed -i -e 's/^upgrade_type.*/upgrade_type = security/' -e 's/^apply_updates.*/apply_updates = yes/' /etc/dnf/automatic.conf
systemctl enable --now dnf-automatic.timer >/dev/null
# No SSH on this host (the security group has no port 22 either); SSM Session Manager instead.
systemctl disable --now sshd.service sshd.socket >/dev/null 2>&1 || true

# ---- 2. The Jam image: download the parts, check the SHA-256, load ----
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
log "downloading s3://$BUCKET/$IMAGE_KEY.part*"
aws s3 cp "s3://$BUCKET/" "$WORK/" --recursive --exclude '*' --include "$IMAGE_KEY.part*" --region "$BUCKET_REGION" --only-show-errors
cat $(ls "$WORK/$IMAGE_KEY".part* | sort -V) > "$WORK/image.tar.gz"
echo "$IMAGE_SHA256  $WORK/image.tar.gz" | sha256sum -c --quiet - || { log "image SHA-256 mismatch: refusing to load"; exit 1; }
log "image SHA-256 ok ($IMAGE_SHA256)"
docker load -q -i "$WORK/image.tar.gz"
docker pull -q "$CADDY_IMAGE" >/dev/null

# ---- 3. Wait until the Elastic IP is ours (ACME validates the address) ----
TOKEN() { curl -sf -X PUT -H 'X-aws-ec2-metadata-token-ttl-seconds: 60' http://169.254.169.254/latest/api/token; }
for _ in $(seq 1 180); do
    IP=$(curl -sf -H "X-aws-ec2-metadata-token: $(TOKEN)" http://169.254.169.254/latest/meta-data/public-ipv4 || true)
    [ "$IP" = "$JAM_PUBLIC_IP" ] && break
    sleep 10
done
[ "${IP:-}" = "$JAM_PUBLIC_IP" ] || { log "Elastic IP $JAM_PUBLIC_IP not associated after 30 min"; exit 1; }

# ---- 4. Identity keys, networks and containers ----
ensure_keys
print_keys
# Caddy's certificate storage, made now (owned by Caddy's uid) so the Jam container can mount it
# read-only before Caddy's first order: the server signs the hashes of the certificates in it.
install -d -o 1000 -g 1000 -m 0700 "$STATE/caddy/data" "$STATE/caddy/config" "$STATE/caddy/data/caddy" "$STATE/caddy/data/caddy/certificates"
docker network inspect jam-int >/dev/null 2>&1 || docker network create --internal jam-int >/dev/null
docker rm -f jam caddy >/dev/null 2>&1 || true

docker run -d --name jam --restart unless-stopped \
    --network jam-int --network-alias jam \
    --read-only --cap-drop ALL --security-opt no-new-privileges \
    --memory 256m --memory-swap 256m --pids-limit 100 --cpus 1.5 \
    -v "$ID_DIR/current.pem:/run/jam-identity/server-key.pem:ro" \
    -v "$STATE/caddy/data/caddy/certificates:/run/jam-tls-certs:ro" \
    -e JAM_TRUST_PROXY=1 -e JAM_LOG_LEVEL=info -e JAM_REGION="$JAM_REGION_NAME" \
    -e JAM_SERVER_KEY_FILE=/run/jam-identity/server-key.pem -e JAM_SERVER_ID="$JAM_REGION_NAME" \
    -e JAM_TLS_CERT_DIR=/run/jam-tls-certs \
    -e JAM_CONNECT_ORIGIN="https://$JAM_PUBLIC_IP" \
    "$IMAGE_TAG" >/dev/null
cat > "$STATE/Caddyfile" <<EOF
{
	admin off
	auto_https disable_redirects
	# Clients connect by IP and send no SNI: answer with the IP certificate.
	default_sni $JAM_PUBLIC_IP
	cert_issuer acme {
		profile shortlived
		disable_http_challenge
	}
	servers {
		timeouts {
			read_header 10s
			idle 2m
		}
	}
	log default {
		output stdout
		format json
		level WARN
	}
}

https://$JAM_PUBLIC_IP {
	reverse_proxy jam:8787 {
		# Caddy replaces X-Forwarded-For from untrusted clients with the peer address;
		# the Jam server (JAM_TRUST_PROXY=1) reads the last entry for its per-IP limits.
		flush_interval -1
	}
}
EOF
chmod 0644 "$STATE/Caddyfile"

docker create --name caddy --restart unless-stopped \
    --user 1000:1000 --read-only --cap-drop ALL --security-opt no-new-privileges \
    --memory 128m --memory-swap 128m --pids-limit 100 \
    --tmpfs /tmp:rw,noexec,nosuid,size=16m \
    -p 443:443/tcp \
    -v "$STATE/Caddyfile:/etc/caddy/Caddyfile:ro" \
    -v "$STATE/caddy/data:/data" -v "$STATE/caddy/config:/config" \
    "$CADDY_IMAGE" >/dev/null
docker network connect jam-int caddy
docker start caddy >/dev/null

# ---- 5. Health check timer (install_monitor is defined above) ----
install_monitor

log "started: jam ($IMAGE_TAG) behind caddy on https://$JAM_PUBLIC_IP"
