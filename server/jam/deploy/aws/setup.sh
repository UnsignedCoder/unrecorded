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
# Layout: Caddy (TLS on 443, Let's Encrypt IP certificate, shortlived profile, TLS-ALPN-01 only)
# reverse-proxies to the Jam container over an internal Docker network; the Jam container has no
# published port and no route out. Port 80 and 22 stay closed (security group), and sshd is off:
# administration is SSM only.
set -euo pipefail
umask 077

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

# ---- 4. Networks and containers ----
docker network inspect jam-int >/dev/null 2>&1 || docker network create --internal jam-int >/dev/null
docker rm -f jam caddy >/dev/null 2>&1 || true

docker run -d --name jam --restart unless-stopped \
    --network jam-int --network-alias jam \
    --read-only --cap-drop ALL --security-opt no-new-privileges \
    --memory 256m --memory-swap 256m --pids-limit 100 --cpus 1.5 \
    -e JAM_TRUST_PROXY=1 -e JAM_LOG_LEVEL=info -e JAM_REGION="$JAM_REGION_NAME" \
    "$IMAGE_TAG" >/dev/null

install -d -o 1000 -g 1000 -m 0700 "$STATE/caddy/data" "$STATE/caddy/config"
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

log "started: jam ($IMAGE_TAG) behind caddy on https://$JAM_PUBLIC_IP"
