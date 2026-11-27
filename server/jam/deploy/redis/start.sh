#!/bin/sh
# Starts redis-server or redis-sentinel for the Jam with ACLs built from secret files (11.7.2, M11).
#   start.sh primary | replica | sentinel
# Nothing listens without authentication: the default user is disabled, and each client gets only
# the commands and keys it needs (ACL allowlists). Secrets are read from /run/secrets and written
# only to a tmpfs, never to the image or the data volume.
# TLS only (M11-26, ADR-0176): no plain TCP port. Clients, replicas and Sentinels must present a
# certificate from the stack's CA (mutual TLS), and replication and Sentinel traffic is TLS too.
# The dev certificates come from deploy/make-tls.ts (run by make-secrets.ts).
set -eu
ROLE="$1"
# Static addresses on the backend network (compose.yaml): this container's, and the initial primary's.
ANNOUNCE_IP="${JAM_REDIS_ANNOUNCE_IP:?}"
PRIMARY_IP="${JAM_REDIS_PRIMARY_IP:?}"
S=/run/secrets
APP_PW="$(cat "$S/redis_app_password")"
REPL_PW="$(cat "$S/redis_replica_password")"
SENT_PW="$(cat "$S/redis_sentinel_password")"
for f in redis_tls_ca redis_tls_server_cert redis_tls_server_key; do
  [ -r "$S/$f" ] || { echo "missing $S/$f: run node deploy/make-secrets.ts" >&2; exit 1; }
done
CONF=/tmp/redis
mkdir -p "$CONF"
chmod 700 "$CONF"

if [ "$ROLE" = "sentinel" ]; then
  # Sentinel rewrites its config file, so it lives on the tmpfs and is rebuilt on every start.
  cat > "$CONF/sentinel.conf" <<EOF
port 0
tls-port 26379
tls-cert-file $S/redis_tls_server_cert
tls-key-file $S/redis_tls_server_key
tls-ca-cert-file $S/redis_tls_ca
tls-auth-clients yes
tls-replication yes
tls-protocols "TLSv1.2 TLSv1.3"
protected-mode no
# Addresses, not names: a killed container's name stops resolving, and Sentinel's blocking
# lookups then put it in TILT mode, where it never fails over (found by chaos 11.9.2).
sentinel resolve-hostnames no
sentinel announce-hostnames no
sentinel announce-ip $ANNOUNCE_IP
user default off
user jam-client on >$SENT_PW -@all +ping +sentinel|get-master-addr-by-name +auth +hello +client|setname
user jam-sentinel on >$SENT_PW +@all
sentinel sentinel-user jam-sentinel
sentinel sentinel-pass $SENT_PW
sentinel monitor jam $PRIMARY_IP 6379 2
sentinel auth-user jam sentinel-mon
sentinel auth-pass jam $SENT_PW
sentinel down-after-milliseconds jam 2000
sentinel failover-timeout jam 10000
sentinel parallel-syncs jam 1
EOF
  chmod 600 "$CONF/sentinel.conf"
  exec redis-sentinel "$CONF/sentinel.conf"
fi

cat > "$CONF/users.acl" <<EOF
user default off
user jam on >$APP_PW ~jam:* &jam:* -@all +ping +auth +hello +select +client|setname +role +get +set +del +exists +type +pexpire +pttl +hget +hset +hgetall +hlen +hincrby +sadd +srem +smembers +scard +zadd +zrange +zrangebyscore +zrem +zcard +multi +exec +discard +eval +publish +subscribe +unsubscribe +xadd +xgroup|create +xreadgroup +xack +xautoclaim +xpending
user replica on >$REPL_PW -@all +psync +replconf +ping
user sentinel-mon on >$SENT_PW allchannels -@all +multi +slaveof +ping +exec +subscribe +config|rewrite +role +publish +info +client|setname +client|kill +script|kill
EOF
chmod 600 "$CONF/users.acl"

set -- --aclfile "$CONF/users.acl" --protected-mode yes --masteruser replica --masterauth "$REPL_PW" \
  --port 0 --tls-port 6379 --tls-cert-file "$S/redis_tls_server_cert" --tls-key-file "$S/redis_tls_server_key" \
  --tls-ca-cert-file "$S/redis_tls_ca" --tls-auth-clients yes --tls-replication yes --tls-protocols "TLSv1.2 TLSv1.3" \
  --appendonly yes --appendfsync everysec --no-appendfsync-on-rewrite yes --save "" \
  --auto-aof-rewrite-percentage 400 --auto-aof-rewrite-min-size 256mb --dir /data --maxmemory 256mb --maxmemory-policy noeviction \
  --replica-announce-ip "$ANNOUNCE_IP" --enable-debug-command no --enable-module-command no
if [ "$ROLE" = "replica" ]; then
  set -- "$@" --replicaof "$PRIMARY_IP" 6379
fi
exec redis-server "$@"
