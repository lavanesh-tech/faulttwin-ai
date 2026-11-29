#!/usr/bin/env bash
# Phase 11: one benchmark pass over the final system. Builds the Release preset with one
# compiler and measures
#   1. ingest     - single-threaded baseline and the bounded pipeline (Phase 2 benchmarks, a
#                   representative subset of the grid), 1,000,000 events per run
#   2. detection  - rolling windows, feature extraction, rules, learned scorers and the
#                   end-to-end scenario path (Phase 4 benchmarks, all of them)
#   3. api        - ApiService::handle in process, no sockets (bench/api_bench.cpp)
#   4. http       - faulttwind over real loopback HTTP, driven by faulttwin_http_load
# Each Google Benchmark runs 5 repetitions; each HTTP configuration runs 3 times. Raw JSON, an
# environment record and summary.md go to results/phase-11/benchmarks/<os>-<compiler>/.
#
# Usage: scripts/run-final-benchmarks.sh [gcc|clang] [--quick]
#   --quick  1 repetition and 1 s HTTP runs; for checking the script, never for reporting.
# FT_BENCH_PORT picks the faulttwind port (default 18080). Needs curl and python3.
set -euo pipefail

compiler="${1:-clang}"
quick="${2:-}"
case "${compiler}" in
  gcc) cc=gcc; cxx=g++ ;;
  clang) cc=clang; cxx=clang++ ;;
  *) echo "unknown compiler '${compiler}' (expected gcc or clang)" >&2; exit 2 ;;
esac
case "$(uname -s)" in
  Darwin) os=macos ;;
  Linux) os=linux ;;
  *) os="$(uname -s | tr '[:upper:]' '[:lower:]')" ;;
esac

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${root}/build/release-${compiler}"
out="${root}/results/phase-11/benchmarks/${os}-${compiler}"
reps=5
http_reps=3
http_ms=5000
warmup_ms=1000
if [[ "${quick}" == "--quick" ]]; then
  out="${out}-quick"
  reps=1
  http_reps=1
  http_ms=1000
  warmup_ms=200
fi
port="${FT_BENCH_PORT:-18080}"
rm -rf "${out}"
mkdir -p "${out}"

cd "${root}"
cmake --preset release -B "${build_dir}" -DCMAKE_C_COMPILER="${cc}" -DCMAKE_CXX_COMPILER="${cxx}"
cmake --build "${build_dir}" --target faulttwin_bench faulttwin_detection_bench \
  faulttwin_api_bench faulttwin_http_load faulttwind
bench_dir="${build_dir}/bench"
daemon="${build_dir}/src/server/faulttwind"

# ---- Environment record (experiment-protocols.md §1) ------------------------
first_line() { "$@" 2>/dev/null | head -1 || echo unknown; }
if [[ -r /proc/cpuinfo ]]; then
  cpu_model="$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //')"
  cpus="$(nproc)"
  mem_kib="$(grep -m1 MemTotal /proc/meminfo | awk '{print $2}')"
else
  cpu_model="$(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo unknown)"
  cpus="$(sysctl -n hw.ncpu 2>/dev/null || echo unknown)"
  mem_kib="$(( $(sysctl -n hw.memsize 2>/dev/null || echo 0) / 1024 ))"
fi
if git -C "${root}" rev-parse HEAD >/dev/null 2>&1; then
  git_commit="$(git -C "${root}" rev-parse HEAD)"
  git_dirty="$(git -C "${root}" status --porcelain | wc -l | tr -d ' ')"
else
  git_commit="not a git repository"
  git_dirty="unknown"
fi
cxx_flags="$(grep -E '^CMAKE_CXX_FLAGS_RELEASE:' "${build_dir}/CMakeCache.txt" | cut -d= -f2-)"
cat > "${out}/environment.json" <<EOF
{
  "date_utc": "$(date -u +%Y-%m-%dT%H:%M:%SZ)",
  "git_commit": "${git_commit}",
  "git_uncommitted_files": "${git_dirty}",
  "os": "${os}",
  "uname": "$(uname -srm)",
  "cpu_model": "${cpu_model}",
  "logical_cpus": "${cpus}",
  "mem_total_kib": "${mem_kib}",
  "cgroup_cpu_max": "$(cat /sys/fs/cgroup/cpu.max 2>/dev/null || echo n/a)",
  "load_average_before": "$(uptime | sed 's/.*load average[s]*: //')",
  "compiler": "$(first_line "${cxx}" --version)",
  "cmake": "$(first_line cmake --version)",
  "build_type": "Release",
  "cxx_flags_release": "${cxx_flags}",
  "google_benchmark": "v1.9.4 (eddb0241389718a23a42db6af5f0164b6e0139af)",
  "repetitions": ${reps},
  "http_repetitions": ${http_reps},
  "http_duration_ms": ${http_ms},
  "http_warmup_ms": ${warmup_ms},
  "quick_mode": $([[ "${quick}" == "--quick" ]] && echo true || echo false)
}
EOF
cat "${out}/environment.json"

gb=(--benchmark_repetitions="${reps}" --benchmark_out_format=json
    --benchmark_context=git_commit="${git_commit}" --benchmark_context=compiler="${compiler}")

# ---- 1. Ingest: baseline + pipeline at 1x1, 2x4 and 4x8, light and heavy work --
# The Phase 2 benchmarks fix their own repetitions (5); --quick narrows the filter instead.
ingest_filter='^BM_(SingleThreadedBaseline/|Pipeline/producers:(1/consumers:1|2/consumers:4|4/consumers:8)/capacity:1024/)'
ingest_extra=()
if [[ "${quick}" == "--quick" ]]; then
  ingest_filter='^BM_(SingleThreadedBaseline/work:0/|Pipeline/producers:2/consumers:4/capacity:1024/work:0/)'
  ingest_extra=(--benchmark_repetitions=1)
fi
"${bench_dir}/faulttwin_bench" --benchmark_filter="${ingest_filter}" \
  ${ingest_extra[@]+"${ingest_extra[@]}"} --benchmark_out_format=json \
  --benchmark_out="${out}/ingest.json" | tee "${out}/ingest.console.txt"

# ---- 2. Detection --------------------------------------------------------------
"${bench_dir}/faulttwin_detection_bench" "${gb[@]}" --benchmark_out="${out}/detection.json" \
  | tee "${out}/detection.console.txt"

# ---- 3. API in process -----------------------------------------------------------
"${bench_dir}/faulttwin_api_bench" "${gb[@]}" --benchmark_out="${out}/api.json" \
  | tee "${out}/api.console.txt"

# ---- 4. HTTP: faulttwind (synthetic source, memory store) over loopback ---------
FT_API_KEY="$(python3 -c 'import secrets; print(secrets.token_hex(16))')"
export FT_API_KEY
pid=""
stop_daemon() {
  if [[ -n "${pid}" ]] && kill -0 "${pid}" 2>/dev/null; then
    kill -TERM "${pid}" 2>/dev/null || true
    wait "${pid}" 2>/dev/null || true
  fi
  pid=""
}
trap stop_daemon EXIT

# Starts faulttwind with the given options. Its log lines go to /dev/null: they are still
# formatted (the access log is part of the request cost), but not written to disk.
start_daemon() {
  "${daemon}" --listen "127.0.0.1:${port}" "$@" > /dev/null 2>&1 &
  pid=$!
  for _ in $(seq 1 100); do
    if [[ "$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:${port}/readyz")" == "200" ]]; then
      return 0
    fi
    kill -0 "${pid}" 2>/dev/null || { echo "faulttwind exited during startup" >&2; exit 1; }
    sleep 0.1
  done
  echo "faulttwind did not become ready on port ${port}" >&2
  exit 1
}

http_out="${out}/http.jsonl"
: > "${http_out}"
# load LABEL HTTP_THREADS LOG_LEVEL PATH CONNECTIONS
load() {
  local label="$1" threads="$2" level="$3" path="$4" conns="$5"
  for rep in $(seq 1 "${http_reps}"); do
    local line
    line="$("${bench_dir}/faulttwin_http_load" --endpoint "127.0.0.1:${port}" --path "${path}" \
      --connections "${conns}" --duration-ms "${http_ms}" --warmup-ms "${warmup_ms}")"
    echo "{\"config\":\"${label}\",\"http_threads\":${threads},\"log_level\":\"${level}\",\"rep\":${rep},\"result\":${line}}" \
      | tee -a "${http_out}"
  done
}

start_daemon --http-threads 2 --log-level info
incidents="$(curl -s "http://127.0.0.1:${port}/api/v1/incidents?limit=500" |
  python3 -c 'import json,sys; print(json.load(sys.stdin)["count"])')"
echo "{\"incidents_in_store_at_start\":${incidents}}" > "${out}/http-fixture.json"
for path in /healthz /api/v1/nodes '/api/v1/incidents?limit=50'; do
  for conns in 1 4 16; do
    load default 2 info "${path}" "${conns}"
  done
done
stop_daemon

start_daemon --http-threads 4 --log-level info
load http-threads-4 4 info /healthz 16
stop_daemon

# Cost of the access log: /api/v1/nodes logs one line per request at info (the probes
# /healthz, /readyz and /metrics log at debug, so they cannot show it).
start_daemon --http-threads 2 --log-level warn
load no-access-log 2 warn /api/v1/nodes 16
stop_daemon

python3 "${root}/scripts/summarize-final-benchmarks.py" "${out}"
echo "Summary: ${out}/summary.md"
