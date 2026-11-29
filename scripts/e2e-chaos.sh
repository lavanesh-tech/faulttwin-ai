#!/usr/bin/env bash
# End-to-end check of Phase 6 against the running Compose lab (FT_INTEGRATION=1, .env loaded).
#
# Usage: scripts/e2e-chaos.sh FT_FAULTCTL FAULTTWIN_CHAOS PORT
#
# 1. ft-faultctl refuses to start without FAULTTWIN_ENV=lab.
# 2. A token file readable by others is refused (lab_token, HTTP 401).
# 3. Requests without the token are 401; the meta-db is refused (known_target, 403).
# 4. An impostor container that carries the lab labels and sits on the lab network, but whose
#    server does not run with faulttwin.lab=on, is refused (lab_guc); attached to a second
#    network it is refused by lab_network. (It is allow-listed only in this test's own config.)
# 5. A latency toxic is applied through Toxiproxy and removed at its deadline; replay pause is
#    applied and reverted on request; every decision is in the audit log.
# 6. faulttwin-chaos runs one short scenario and writes a complete dataset.
# Exits 77 (CTest: skipped) without FT_INTEGRATION=1. Needs curl and docker.
set -euo pipefail

if [[ $# -ne 3 ]]; then
  echo "usage: $0 FT_FAULTCTL FAULTTWIN_CHAOS PORT" >&2
  exit 2
fi
if [[ "${FT_INTEGRATION:-}" != "1" ]]; then
  echo "SKIP: set FT_INTEGRATION=1 with the lab running"
  exit 77
fi
faultctl="$1"
chaos="$2"
port="$3"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
base="http://127.0.0.1:${port}"
work="$(mktemp -d)"
impostor="faulttwin-e2e-impostor-$$"
pid=""

cleanup() {
  if [[ -n "${pid}" ]] && kill -0 "${pid}" 2>/dev/null; then
    kill -TERM "${pid}" 2>/dev/null || true
    wait "${pid}" 2>/dev/null || true
  fi
  docker rm -f "${impostor}" >/dev/null 2>&1 || true
  docker network rm "${impostor}-net" >/dev/null 2>&1 || true
  rm -rf "${work}"
}
trap cleanup EXIT

fail() {
  echo "FAIL: $*" >&2
  if [[ -f "${work}/faultctl.log" ]]; then
    tail -20 "${work}/faultctl.log" >&2
  fi
  exit 1
}

pass() {
  echo "ok: $*"
}

token="$(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n')"
(umask 077 && printf '%s\n' "${token}" > "${work}/token")

start_faultctl() {
  local config="$1"
  for _ in $(seq 1 100); do
    curl -s -o /dev/null "${base}/v1/healthz" || break
    sleep 0.1
  done
  FAULTTWIN_ENV=lab "${faultctl}" --listen "127.0.0.1:${port}" --lab-config "${config}" \
    --token-file "${work}/token" --audit-log "${work}/audit.jsonl" --reap-interval-ms 100 \
    > "${work}/faultctl.log" 2>&1 &
  pid=$!
  for _ in $(seq 1 50); do
    if curl -fsS "${base}/v1/healthz" >/dev/null 2>&1; then
      return 0
    fi
    kill -0 "${pid}" 2>/dev/null || fail "ft-faultctl exited at startup (port ${port} in use?)"
    sleep 0.1
  done
  fail "ft-faultctl did not start"
}

stop_faultctl() {
  kill -TERM "${pid}"
  wait "${pid}" || fail "ft-faultctl did not stop cleanly"
  pid=""
}

status_of() {
  curl -s -o "${work}/body" -w '%{http_code}' "$@"
}

post_fault() {
  status_of -X POST -H "Authorization: Bearer ${2:-${token}}" -H 'Content-Type: application/json' \
    -d "$1" "${base}/v1/faults"
}

# 1. Environment guard at startup.
if FAULTTWIN_ENV=production "${faultctl}" --listen "127.0.0.1:${port}" >/dev/null 2>&1; then
  fail "ft-faultctl started with FAULTTWIN_ENV=production"
fi
if env -u FAULTTWIN_ENV "${faultctl}" --listen "127.0.0.1:${port}" >/dev/null 2>&1; then
  fail "ft-faultctl started without FAULTTWIN_ENV"
fi
pass "refuses to start outside the lab"

# A test copy of the allow-list that also lists the impostor container.
sed 's|"nodes": \[|"nodes": [\n    {"node": "impostor", "service": "impostor", "role": "replica", "proxies": {}},|' \
  "${root}/lab/faultctl/lab-targets.json" > "${work}/targets.json"
start_faultctl "${work}/targets.json"

pause_replica='{"kind":"node_pause","target":"pg-replica-2","duration_ms":3000,"experiment_id":"e2e"}'

# 2. Token file readable by others.
chmod 644 "${work}/token"
code="$(post_fault "${pause_replica}")"
[[ "${code}" == "401" ]] || fail "world-readable token: expected 401, got ${code}"
chmod 600 "${work}/token"
pass "token file readable by others is refused"

# 3. No token, wrong token, meta-db.
code="$(status_of "${base}/v1/faults")"
[[ "${code}" == "401" ]] || fail "GET without token: expected 401, got ${code}"
code="$(post_fault "${pause_replica}" "$(printf 'x%.0s' $(seq 1 64))")"
[[ "${code}" == "401" ]] || fail "wrong token: expected 401, got ${code}"
code="$(post_fault '{"kind":"node_crash","target":"meta-db","duration_ms":3000,"experiment_id":"e2e"}')"
[[ "${code}" == "403" ]] || fail "meta-db: expected 403, got ${code}"
grep -q '"guard":"known_target","passed":false' "${work}/body" || fail "meta-db not refused by known_target"
[[ "$(docker inspect -f '{{.State.Status}}' faulttwin-lab-meta-db-1 2>/dev/null || echo running)" == "running" ]] \
  || fail "meta-db is not running"
pass "missing/wrong token and the meta-db are refused"

# 4. Impostor container: lab labels and network, no faulttwin.lab GUC.
image="$(docker inspect -f '{{.Config.Image}}' faulttwin-lab-pg-primary-1)"
docker run -d --name "${impostor}" --network faulttwin-lab \
  --label faulttwin.role=lab-target --label com.docker.compose.project=faulttwin-lab \
  --label com.docker.compose.service=impostor -e POSTGRES_PASSWORD=impostor "${image}" >/dev/null
for _ in $(seq 1 60); do
  if docker exec "${impostor}" pg_isready -U postgres -h 127.0.0.1 >/dev/null 2>&1; then
    break
  fi
  sleep 1
done
sleep 2
code="$(post_fault '{"kind":"node_pause","target":"impostor","duration_ms":3000,"experiment_id":"e2e"}')"
[[ "${code}" == "403" ]] || fail "impostor: expected 403, got ${code}"
grep -q '"guard":"lab_guc","passed":false' "${work}/body" || fail "impostor not refused by lab_guc: $(cat "${work}/body")"
[[ "$(docker inspect -f '{{.State.Paused}}' "${impostor}")" == "false" ]] || fail "impostor was paused"
docker network create "${impostor}-net" >/dev/null
docker network connect "${impostor}-net" "${impostor}"
code="$(post_fault '{"kind":"node_pause","target":"impostor","duration_ms":3000,"experiment_id":"e2e"}')"
[[ "${code}" == "403" ]] || fail "impostor on two networks: expected 403, got ${code}"
grep -q '"guard":"lab_network","passed":false' "${work}/body" || fail "second network not refused by lab_network"
pass "impostor without faulttwin.lab=on, or on a second network, is refused"

# 5. Latency toxic with a deadline; replay pause reverted on request.
code="$(post_fault '{"kind":"network_latency","target":"pg-primary","path":"client","params":{"latency_ms":50},"duration_ms":2000,"experiment_id":"e2e"}')"
[[ "${code}" == "201" ]] || fail "latency: expected 201, got ${code}: $(cat "${work}/body")"
id="$(sed -E 's/.*"id":"([^"]+)".*/\1/' "${work}/body")"
curl -fsS "http://127.0.0.1:${FT_TOXIPROXY_ADMIN_PORT:-58474}/proxies/client-pg-primary/toxics" | grep -q "\"ft-${id}\"" \
  || fail "toxic ft-${id} is not on the client proxy"
sleep 3
curl -fsS "http://127.0.0.1:${FT_TOXIPROXY_ADMIN_PORT:-58474}/proxies/client-pg-primary/toxics" | grep -q "\"ft-${id}\"" \
  && fail "toxic ft-${id} outlived its deadline"
grep -q "\"event\":\"reverted\",\"data\":{\"request_id\":\"\",\"fault_id\":\"${id}\",\"reason\":\"deadline\"" "${work}/audit.jsonl" \
  || fail "deadline revert not audited"
pass "latency toxic applied and removed at its deadline"

code="$(post_fault '{"kind":"replication_stall","target":"pg-replica-1","duration_ms":30000,"experiment_id":"e2e"}')"
[[ "${code}" == "201" ]] || fail "replay pause: expected 201, got ${code}: $(cat "${work}/body")"
id="$(sed -E 's/.*"id":"([^"]+)".*/\1/' "${work}/body")"
state="$(docker exec faulttwin-lab-pg-replica-1-1 psql -X -A -t -U postgres -c 'SELECT pg_get_wal_replay_pause_state()')"
[[ "${state}" == "paused" || "${state}" == "pause requested" ]] || fail "replay is '${state}'"
code="$(status_of -X DELETE -H "Authorization: Bearer ${token}" "${base}/v1/faults/${id}")"
[[ "${code}" == "200" ]] || fail "revert: expected 200, got ${code}"
state="$(docker exec faulttwin-lab-pg-replica-1-1 psql -X -A -t -U postgres -c 'SELECT pg_get_wal_replay_pause_state()')"
[[ "${state}" == "not paused" ]] || fail "replay is still '${state}'"
for event in guard_evaluation revert_registered applied reverted; do
  grep -q "\"event\":\"${event}\"" "${work}/audit.jsonl" || fail "audit log has no ${event}"
done
grep -q "${token}" "${work}/audit.jsonl" && fail "the token was written to the audit log"
pass "replay pause applied and reverted; audit log complete"
stop_faultctl

# 6. One short experiment through faulttwin-chaos.
start_faultctl "${root}/lab/faultctl/lab-targets.json"
FT_FAULTCTL_ADDR="127.0.0.1:${port}" FT_FAULTCTL_TOKEN_FILE="${work}/token" \
  "${chaos}" run --out "${work}/datasets" --environment e2e "${root}/tests/integration/scenarios" \
  > "${work}/chaos.out" 2> "${work}/chaos.err" || { cat "${work}/chaos.out" "${work}/chaos.err" >&2; fail "faulttwin-chaos run failed"; }
cat "${work}/chaos.out"
run_dir="${work}/datasets/e2e-replay-pause/run-01"
for f in scenario.json observations.csv oracle.csv labels.csv events.jsonl detections.jsonl outcome.json manifest.json; do
  [[ -s "${run_dir}/${f}" || "${f}" == detections.jsonl ]] || fail "dataset file ${f} is missing or empty"
done
grep -q '"valid":true' "${run_dir}/outcome.json" || fail "the run is not valid: $(head -c 400 "${run_dir}/outcome.json")"
grep -q '"no_acknowledged_write_lost":{"passed":true' "${run_dir}/outcome.json" || fail "integrity check failed"
grep -q '"all_faults_reverted":{"passed":true' "${run_dir}/outcome.json" || fail "a fault was left active"
grep -q '"schema":"faulttwin.dataset.v1"' "${run_dir}/manifest.json" || fail "manifest schema"
[[ -s "${work}/datasets/index.csv" && -s "${work}/datasets/campaign.json" ]] || fail "campaign files missing"
stop_faultctl
pass "faulttwin-chaos wrote a complete, valid dataset"
echo "e2e-chaos: all checks passed"
