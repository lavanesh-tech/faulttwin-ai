#!/usr/bin/env bash
# Replica bootstrap. On first start (empty data directory) clone the primary with
# pg_basebackup using this replica's pre-created physical slot, then hand over to the
# image's normal entrypoint, which sees a populated data directory and skips initdb.
#
# Phase 6: replication goes through Toxiproxy (FT_PRIMARY_HOST=toxiproxy, FT_PRIMARY_PORT
# 8433/8434). On every start the passfile is rewritten (host and port wildcards, so it matches
# whatever primary_conninfo names) and primary_conninfo's host and port are set from the
# environment, so a data volume created before Phase 6 is re-pointed without a reset.
set -euo pipefail

: "${FT_PRIMARY_HOST:?}" "${FT_REPLICATION_SLOT:?}" "${FT_REPLICATION_PASSWORD:?}"
FT_PRIMARY_PORT="${FT_PRIMARY_PORT:-5432}"
PGDATA="${PGDATA:-/var/lib/postgresql/data}"
passfile="${PGDATA}/.ft_replication_pgpass"

if [[ ! -s "${PGDATA}/PG_VERSION" ]]; then
  echo "replica-entrypoint: cloning ${FT_PRIMARY_HOST} with slot ${FT_REPLICATION_SLOT}"
  mkdir -p "${PGDATA}"
  chown postgres:postgres "${PGDATA}"
  chmod 700 "${PGDATA}"

  # The password is never put on a command line or into postgresql.auto.conf. The clone reads
  # it from a temporary 0600 passfile (pg_basebackup -R would copy a PGPASSWORD value into
  # primary_conninfo; with a passfile it records only the file's path). Afterwards the
  # passfile moves into the data volume and primary_conninfo points at it, so the WAL
  # receiver can reconnect after restarts.
  tmp_passfile="$(mktemp)"
  printf '*:*:replication:ft_replicator:%s\n' "${FT_REPLICATION_PASSWORD}" > "${tmp_passfile}"
  chown postgres:postgres "${tmp_passfile}"
  chmod 600 "${tmp_passfile}"
  for attempt in $(seq 1 30); do
    if gosu postgres env PGPASSFILE="${tmp_passfile}" pg_basebackup \
        --host="${FT_PRIMARY_HOST}" --port="${FT_PRIMARY_PORT}" --username=ft_replicator \
        --pgdata="${PGDATA}" --wal-method=stream --slot="${FT_REPLICATION_SLOT}" \
        --write-recovery-conf --checkpoint=fast --no-password; then
      break
    fi
    if [[ "${attempt}" -eq 30 ]]; then
      echo "replica-entrypoint: pg_basebackup failed 30 times; giving up" >&2
      exit 1
    fi
    echo "replica-entrypoint: pg_basebackup attempt ${attempt} failed; retrying in 2s"
    find "${PGDATA}" -mindepth 1 -delete
    sleep 2
  done

  mv "${tmp_passfile}" "${passfile}"
  # pg_basebackup -R recorded the temporary passfile path; point it at the permanent one.
  sed -i "s|passfile=''${tmp_passfile}''|passfile=''${passfile}''|" "${PGDATA}/postgresql.auto.conf"
  if ! grep -q "passfile=''${passfile}''" "${PGDATA}/postgresql.auto.conf"; then
    echo "replica-entrypoint: could not set passfile in primary_conninfo" >&2
    exit 1
  fi
  if grep -q 'password=' "${PGDATA}/postgresql.auto.conf"; then
    echo "replica-entrypoint: refusing to start, a password was written to postgresql.auto.conf" >&2
    exit 1
  fi
fi

# Every start: refresh the passfile and point primary_conninfo at FT_PRIMARY_HOST:PORT.
auto_conf="${PGDATA}/postgresql.auto.conf"
umask 077
printf '*:*:replication:ft_replicator:%s\n' "${FT_REPLICATION_PASSWORD}" > "${passfile}"
chown postgres:postgres "${passfile}"
chmod 600 "${passfile}"
if ! grep -q "^primary_conninfo = '.*host=" "${auto_conf}"; then
  echo "replica-entrypoint: primary_conninfo with a host is missing from ${auto_conf}" >&2
  exit 1
fi
# pg_basebackup -R writes host=''name'' (quoted) or host=name; both forms are replaced.
sed -i -E "/^primary_conninfo = /{s/ host=''[^']*''/ host=${FT_PRIMARY_HOST}/; s/ host=[^ ']+/ host=${FT_PRIMARY_HOST}/; s/ port=('')?[0-9]+('')?/ port=${FT_PRIMARY_PORT}/}" "${auto_conf}"
conninfo="$(grep "^primary_conninfo = " "${auto_conf}")"
if [[ "${conninfo}" != *" host=${FT_PRIMARY_HOST} "* || "${conninfo}" != *" port=${FT_PRIMARY_PORT} "* ]]; then
  echo "replica-entrypoint: could not point primary_conninfo at ${FT_PRIMARY_HOST}:${FT_PRIMARY_PORT}" >&2
  exit 1
fi
echo "replica-entrypoint: replicating from ${FT_PRIMARY_HOST}:${FT_PRIMARY_PORT}"

exec docker-entrypoint.sh "$@"
