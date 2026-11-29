#!/usr/bin/env bash
# Run a chaos campaign against the Docker Compose lab and write labelled datasets.
#
# Usage: scripts/run-chaos-campaign.sh [build-dir] [faulttwin-chaos run options...]
#   build-dir defaults to build/debug. Options are passed to `faulttwin-chaos run`, for example
#   --repeat 2, --only id1,id2, --out DIR (default results/phase-06/datasets).
#
# Loads .env, brings the lab up, starts ft-faultctl with FAULTTWIN_ENV=lab on 127.0.0.1:58475
# (lab token .lab/faultctl.token from scripts/lab-init-env.sh), runs every scenario in
# scenarios/, stops the controller (which reverts anything still active) and copies the
# controller's audit log next to the datasets. Lab only: never point it at another system.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${root}/build/debug"
if [[ $# -gt 0 && "$1" != --* ]]; then
  build_dir="$1"
  shift
fi
faultctl="${build_dir}/src/faultctl/ft-faultctl"
chaos="${build_dir}/src/chaos_cli/faulttwin-chaos"
for bin in "${faultctl}" "${chaos}"; do
  if [[ ! -x "${bin}" ]]; then
    echo "error: ${bin} not built (needs libpq and jsoncpp)" >&2
    exit 2
  fi
done
if [[ ! -f "${root}/.env" || ! -f "${root}/.lab/faultctl.token" ]]; then
  echo "error: run scripts/lab-init-env.sh first (.env and .lab/faultctl.token)" >&2
  exit 2
fi
out="${root}/results/phase-06/datasets"
args=("$@")
for ((i = 0; i < ${#args[@]}; i++)); do
  if [[ "${args[i]}" == "--out" && $((i + 1)) -lt ${#args[@]} ]]; then
    out="${args[i + 1]}"
  fi
done

set -a
# shellcheck disable=SC1091
. "${root}/.env"
set +a
cd "${root}"
for attempt in 1 2 3 4 5; do
  if docker compose up -d --wait; then
    break
  fi
  if [[ ${attempt} -eq 5 ]]; then
    echo "error: the lab did not become healthy" >&2
    exit 1
  fi
  sleep 3
done

mkdir -p "${out}"
audit="${root}/.lab/faultctl-audit.jsonl"
start_line=$(( $( (cat "${audit}" 2>/dev/null || true) | wc -l) + 1 ))
FAULTTWIN_ENV=lab "${faultctl}" --log-level warn > "${out}/faultctl.log" 2>&1 &
pid=$!
cleanup() {
  if kill -0 "${pid}" 2>/dev/null; then
    kill -TERM "${pid}" 2>/dev/null || true
    wait "${pid}" 2>/dev/null || true
  fi
}
trap cleanup EXIT
for _ in $(seq 1 50); do
  curl -fsS http://127.0.0.1:58475/v1/healthz >/dev/null 2>&1 && break
  kill -0 "${pid}" 2>/dev/null || { cat "${out}/faultctl.log" >&2; exit 1; }
  sleep 0.1
done

commit="$(git -C "${root}" rev-parse --short HEAD 2>/dev/null || echo unknown)"
if [[ -n "$(git -C "${root}" status --porcelain 2>/dev/null || true)" ]]; then
  commit="${commit}-dirty"
fi
label="${FAULTTWIN_RESULTS_LABEL:-$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m)}"
status=0
FT_GIT_COMMIT="${commit}" "${chaos}" run --out "${out}" --environment "${label}" "$@" \
  "${root}/scenarios" || status=$?

kill -TERM "${pid}"
wait "${pid}" || status=1
trap - EXIT
tail -n "+${start_line}" "${audit}" > "${out}/faultctl-audit.jsonl" 2>/dev/null || true
echo "datasets: ${out}"
echo "summary: ${out}/campaign.json"
exit "${status}"
