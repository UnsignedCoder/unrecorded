#!/bin/sh
# Runs once, as the Postgres superuser, when the official postgres image initialises an empty data
# directory (/docker-entrypoint-initdb.d). Creates the three least-privilege roles (11.3, M11):
#
#   jam_migrator  owns schema jam; runs migrations (npm run migrate); no superuser, no CREATEROLE
#   jam_writer    the persistence worker: INSERT on the summary tables and ensure_partitions()
#   jam_reader    dashboards and analysis: SELECT only
#
# Passwords come from files (Docker/Kubernetes secrets) or the environment, never from this
# repository. psql variables (:'name') quote them as literals, so no SQL is built by hand.
set -eu

read_secret() {
  # $1 = variable name; reads ${1}_FILE if set, else $1.
  eval "file=\${${1}_FILE:-}"
  if [ -n "$file" ]; then cat "$file"; else eval "printf '%s' \"\${$1:-}\""; fi
}

MIGRATOR_PW="$(read_secret JAM_PG_MIGRATOR_PASSWORD)"
WRITER_PW="$(read_secret JAM_PG_WRITER_PASSWORD)"
READER_PW="$(read_secret JAM_PG_READER_PASSWORD)"
for v in "$MIGRATOR_PW" "$WRITER_PW" "$READER_PW"; do
  if [ "${#v}" -lt 16 ]; then echo "00-roles.sh: every JAM_PG_*_PASSWORD must be at least 16 characters" >&2; exit 1; fi
done

psql -v ON_ERROR_STOP=1 --username "$POSTGRES_USER" --dbname "$POSTGRES_DB" \
  -v migrator_pw="$MIGRATOR_PW" -v writer_pw="$WRITER_PW" -v reader_pw="$READER_PW" <<'SQL'
CREATE ROLE jam_migrator LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS PASSWORD :'migrator_pw';
CREATE ROLE jam_writer   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS PASSWORD :'writer_pw' CONNECTION LIMIT 20;
CREATE ROLE jam_reader   LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS PASSWORD :'reader_pw' CONNECTION LIMIT 10;
-- Nobody but the owner may create objects anywhere in this database.
REVOKE ALL ON DATABASE :"DBNAME" FROM PUBLIC;
GRANT CONNECT ON DATABASE :"DBNAME" TO jam_migrator, jam_writer, jam_reader;
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
CREATE SCHEMA jam AUTHORIZATION jam_migrator;
-- Statement timeouts bound what a stuck or abused session can hold.
ALTER ROLE jam_writer SET statement_timeout = '5s';
ALTER ROLE jam_reader SET statement_timeout = '30s';
ALTER ROLE jam_writer SET search_path = jam, pg_catalog;
ALTER ROLE jam_reader SET search_path = jam, pg_catalog;
SQL
echo "00-roles.sh: roles jam_migrator, jam_writer, jam_reader created"
