# FaultTwin

**A C++20 reliability and chaos-engineering platform for PostgreSQL.** It monitors a primary and
two streaming replicas, detects failures with a rule engine, records incidents behind a REST API,
and runs 37 real failure scenarios in a guarded lab to measure what users and the monitor
actually experienced.

Built by one developer (Lavanesh) from design to benchmarks in 12 phases. Every number on this
page comes from a result file committed in `results/`.

## The problem

When a database cluster has trouble, a business needs two answers: did we lose customer data, and
how long were customers affected before anyone was alerted? Most teams learn their monitoring
blind spots during a real outage. FaultTwin measures them beforehand by breaking a lab cluster on
purpose and comparing what the monitor saw with ground truth.

## Results at a glance

| What was measured | Result |
| --- | --- |
| Data safety in 74 chaos runs (37 scenarios x 2) | **0 of 83,533** acknowledged writes lost |
| Recovery | 74/74 runs inside the 60 s recovery target; median **1.0 s** after the fault was removed |
| Monitoring blind spot | **60%** of user-impact seconds (445 of 739) had no alert yet; client-side network faults were never detected |
| HTTP API (Apple M5 Pro, loopback) | **109.0k requests/s** on `/api/v1/nodes`, p99 0.27 ms, **0 failed of 16,050,143** |
| Concurrent ingest | **5.0x** a single thread for CPU-heavy events (and slower for tiny events, reported too) |
| Quality | **477 tests** on GCC, Clang and AppleClang; clean under ASan, UBSan and TSan; GitHub Actions CI |

Measured on one three-node Docker lab; not production. Full context and caveats:
[project walkthrough](docs/project-walkthrough.md), [verified results](docs/evaluation/verified-results.md),
[limitations](docs/evaluation/limitations.md).

## How it works

```
 load generator ──► Toxiproxy ──► PostgreSQL primary ──► replica 1, replica 2
                        ▲                  │  (replication also through Toxiproxy)
   ft-faultctl ─────────┘   (13 fault kinds, 11 safety guards, audit log, auto-revert)
                                           │
 faulttwin-monitor (read-only role, deadlines, quality per value)
        │
        ▼
 bounded ingest pipeline ──► rolling-window features ──► rule engine
        │
        ▼
 faulttwind: incidents in a separate PostgreSQL meta-db, REST API (/api/v1),
             Prometheus metrics, JSON logs
        │
 faulttwin-chaos (scenarios, ground truth, labelled datasets) ──► faulttwin-recovery
             (time to detect, time to recover, user-impact seconds, RTO, RPO)
```

## What I built

- **Concurrency:** a bounded multi-producer, multi-consumer queue with three overload policies,
  `std::jthread` and `stop_token` cancellation, and exact accounting so nothing is dropped
  silently.
- **PostgreSQL collector:** libpq wrapped in RAII, asynchronous queries with client and server
  deadlines, a least-privilege read-only role, and a quality tag on every value.
- **Detection:** event-time rolling windows, a versioned 90-feature schema, and rules with
  sustain, hysteresis, cooldown and three-valued logic for missing data.
- **Service:** `faulttwind` with a versioned REST API on Drogon, a PostgreSQL incident store with
  migrations, an ordered retry queue for store outages, Prometheus metrics and JSON logs.
- **Chaos lab:** a guarded fault controller, Toxiproxy on every network path, 37 scenario files,
  and a runner that records monitored and ground-truth telemetry for every run.
- **Evaluation and performance:** a recovery evaluator whose output is byte-identical on Linux and
  macOS, Google Benchmark suites, and an in-tree HTTP load generator.
- **Engineering practice:** CMake presets with sanitizers, clang-tidy, clang-format, GitHub
  Actions, 26 architecture decision records, and a report for every phase.

**Tech stack:** C++20, CMake, GoogleTest, Google Benchmark, PostgreSQL 17, libpq, Drogon, Docker
Compose, Toxiproxy, Prometheus, Grafana, GitHub Actions, Linux and macOS.

## Project status

Phases 0 to 6, 9 and 11 are built and measured; Phase 12 (documentation) is in review. The
original plan also had ML prediction, a digital-twin simulator and an AI summary dashboard; those
were dropped on 2026-11-29 to focus on the systems work. Tracker: [`docs/PROGRESS.md`](docs/PROGRESS.md).

## Build and test (details)

Requirements: CMake ≥ 3.25, Ninja, GCC ≥ 13 or Clang ≥ 18, network access to github.com for the
first configure (GoogleTest is fetched at a pinned commit). Sanitizer builds with Clang on Ubuntu
also need `libclang-rt-18-dev`. The PostgreSQL collector and its tests need libpq
(`sudo apt-get install libpq-dev` or `brew install libpq`; found automatically on macOS); without
it they are skipped and everything else still builds. `faulttwind` also needs jsoncpp
(`sudo apt-get install libjsoncpp-dev uuid-dev zlib1g-dev` or `brew install jsoncpp`); Drogon itself
is fetched at a pinned commit on the first configure. Without jsoncpp `faulttwind` is skipped.

```bash
cmake --preset debug          # or: release, asan-ubsan, tsan
cmake --build --preset debug
ctest --preset debug

# Everything, with full logs saved under results/phase-06/<compiler>/
scripts/verify-presets.sh gcc
scripts/verify-presets.sh clang

# Benchmarks (Release build; writes JSON, CSV and a summary under results/phase-02/benchmarks/)
scripts/run-benchmarks.sh gcc
```

## PostgreSQL lab and monitor

Needs Docker (Docker Desktop on macOS) with Compose v2.

```bash
scripts/lab-init-env.sh                  # creates .env with random passwords (git-ignored)
docker compose up -d --wait              # primary + 2 replicas on 127.0.0.1:55432-55434
set -a; . ./.env; set +a                 # exports FT_MONITOR_* for the monitor and tests
./build/debug/src/monitor/faulttwin-monitor --cycles 3
./build/debug/src/monitor/faulttwin-monitor --cycles 10 --interval-ms 500 --format json
scripts/run-integration-tests.sh build/debug   # FT_INTEGRATION=1 ctest -L integration
docker compose down -v                   # stop and delete the lab data
```

Integration tests that need the cluster are skipped unless `FT_INTEGRATION=1`, so a plain `ctest`
passes without Docker. `scripts/measure-collection.sh` records collection cost and freshness.

## faulttwind (incidents and HTTP API)

```bash
set -a; . ./.env; set +a                 # FT_API_KEY, FT_METADB_*, FT_MONITOR_*
./build/debug/src/server/faulttwind --source postgres --store postgres   # live lab, meta-db
./build/debug/src/server/faulttwind                                      # synthetic, in memory
curl -s 127.0.0.1:8080/readyz
curl -s '127.0.0.1:8080/api/v1/incidents?state=open&limit=10'
curl -s -X POST -H "Authorization: Bearer $FT_API_KEY" -H 'Content-Type: application/json' \
     -d '{"by":"me","note":"looking"}' 127.0.0.1:8080/api/v1/incidents/1/acknowledge
docker compose --profile observability up -d   # Prometheus on :59090, Grafana on :53000
```

The API contract is [`docs/api/openapi.yaml`](docs/api/openapi.yaml). The synthetic source replays
a Phase 4 scenario, so every value it reports is generated, not measured.

## Anomaly detection

```bash
./build/release/src/detect/faulttwin-detect evaluate --out /tmp/detect   # tune on seeds 1-40, test on 1001-1040 and 2001-2040
./build/release/src/detect/faulttwin-detect scenario --seed 3            # one scenario: ground truth and detections
./build/debug/src/monitor/faulttwin-monitor --cycles 30 --detect         # live: rules on the lab (needs .env loaded)
```

The scenarios are synthetic and illustrative; their results show how the rules behave, not how
well they detect real PostgreSQL failures. The Phase 6 campaign below measures that on the lab.

## Chaos experiments and datasets

Lab only: `ft-faultctl` refuses unless every one of its 11 guards passes (lab environment, private
token, allow-listed and labelled target, lab GUC, loopback, duration limits), and audits every
decision to `.lab/faultctl-audit.jsonl`.

```bash
./build/debug/src/chaos_cli/faulttwin-chaos validate scenarios
scripts/run-chaos-campaign.sh build/debug --only db-pause-replica-1 --out /tmp/chaos-quick
scripts/run-chaos-campaign.sh build/debug --repeat 2
```

Each run writes `results/phase-06/datasets/<scenario>/run-NN/`: oracle and monitored telemetry,
per-second labels, events, detections, the outcome and a SHA-256 manifest. One campaign
(37 scenarios × 2, one Linux container): 72/74 outcomes matched predictions, no acknowledged write
lost, and the Phase 4 rules detected 28/82 fault steps. Details in the
[Phase 6 report](docs/phase-reports/phase-06.md).

## Recovery evaluation

`faulttwin-recovery` turns the recorded chaos runs into incident timelines: time to detect, time
to impact, user-impact seconds, the part of the impact with no alert yet, write downtime, time to
recover, RTO / RPO compliance and unserved writes, per fault type (ADR-0025).

```bash
./build/debug/src/recovery_cli/faulttwin-recovery results/phase-06/datasets /tmp/recovery
```

On the 74 Phase 6 runs (one Linux container lab): 36 runs affected users; 445 of the 739
user-impact seconds (60%) came before any alert, and all 184 s of client-path network impact went
unalerted. PostgreSQL recovered within 1 s (median) of each fault being removed, every run met the
60 s RTO, and no acknowledged write was lost. Details in the
[Phase 9 report](docs/phase-reports/phase-09.md).

## Performance

One script measures the final system: ingest, detection, the HTTP API in process and
`faulttwind` over loopback HTTP (ADR-0026).

```bash
scripts/run-final-benchmarks.sh clang
```

In one 4-vCPU Linux cloud container (Clang 18, Release, medians, not independently reproduced):
faulttwind served 94.8k requests/s on `/healthz` and 68.7k requests/s on `/api/v1/nodes` with 16
connections and 2 HTTP threads, p99 under 0.65 ms, with no failed request in about 11.7 million;
an incident read takes 4.2 µs inside the API and feature extraction plus rules 3.3 µs per feature
vector. The access log costs about 15% of HTTP throughput. On the owner's Mac (Apple M5 Pro,
AppleClang 21) the same script measured 160.8k and 109.0k requests/s (p99 0.16 / 0.27 ms) with
0 failed of about 16 million, 1.5 µs per feature vector, and a 5.0× ingest speed-up over one
thread at 4 producers × 8 consumers for CPU-heavy events. Details in the
[Phase 11 report](docs/phase-reports/phase-11.md).

## Try the synthetic CLI

```bash
./build/debug/src/cli/faulttwin-synth --nodes 3 --samples-per-node 2 --invalid-fraction 0.5 --seed 3
./build/debug/src/cli/faulttwin-synth --nodes 5 --samples-per-node 1000 --seed 7 \
    --invalid-fraction 0.2 --format jsonl --quiet
./build/debug/src/cli/faulttwin-synth --help
```

Exit status 0 means the validator agreed with the injected ground truth for every sample.

## Repository layout (current)

```
include/faulttwin/telemetry/   Public headers: node id, role, sample, validation, synthetic generator
include/faulttwin/concurrency/ Bounded queue, unbounded reference queue, queue result types
include/faulttwin/ingest/      Order tracker, event processor, pipeline, single-threaded baseline
include/faulttwin/collectors/  Reading quality, LSN, SQL session, PostgreSQL snapshot, rates,
                               topology, Linux resources, libpq adapter
include/faulttwin/features/    Observation, rolling window, feature schema, extractor, adapters
include/faulttwin/detection/   Rules, rule engine, online detector, scenarios, evaluation, JSON
include/faulttwin/core/        JSON parser and writer, time conversion, structured logger
include/faulttwin/observability/  Prometheus metrics registry
include/faulttwin/storage/     Incident model, store interface, memory and PostgreSQL stores, recorder
include/faulttwin/api/         HTTP request/response, API service, status board
src/telemetry/                 Library implementation
src/concurrency/, src/ingest/  Library implementations
bench/                         Google Benchmark suite (Release only)
src/collectors/                Collector implementation (src/collectors/pg/: libpq adapter)
src/monitor/                   faulttwin-monitor CLI
src/features/, src/detection/  Feature and detection libraries
src/detect/                    faulttwin-detect CLI (tuning and evaluation on synthetic scenarios)
src/cli/                       faulttwin-synth (options + report are a small testable library)
src/core/, src/observability/, src/storage/, src/api/  Phase 5 libraries
src/server/                    faulttwind (options, monitor loop, Drogon adapter, main)
src/faults/, src/faultctl/     Fault model, guards, controller, backends; ft-faultctl
src/chaos/, src/chaos_cli/     Scenarios, load generator, labels, analysis; faulttwin-chaos
scenarios/                     The 37 chaos scenarios
tests/unit/                    GoogleTest suites
tests/integration/             Tests against the Compose lab (skipped without FT_INTEGRATION=1)
tests/cli/                     CLI determinism checks (CMake scripts)
compose.yaml, lab/             Lab cluster and meta-db definition, init and replica bootstrap scripts
infra/                         Prometheus scrape config, Grafana provisioning and dashboard
docs/api/openapi.yaml          HTTP API contract (v1)
.env.example                   Lab configuration template (copy to .env; never commit .env)
cmake/                         Warnings, sanitizers, pinned dependencies
scripts/verify-presets.sh      Configure/build/test every preset and save logs
scripts/run-benchmarks.sh      Release build + benchmarks + environment record
scripts/summarize-benchmarks.py  JSON -> runs.csv, summary.csv, summary.md (bootstrap CIs)
scripts/lab-init-env.sh        Create .env with random passwords
scripts/run-integration-tests.sh, measure-collection.sh  Lab tests and collection measurements
scripts/features-reference.py  Exact-arithmetic reference for the feature golden fixture
scripts/run-detection-benchmarks.sh  Release build + Phase 4 benchmarks
scripts/run-final-benchmarks.sh  Phase 11: ingest, detection, API and HTTP benchmarks + summary
scripts/e2e-faulttwind.sh      Start faulttwind and check it over real HTTP
scripts/e2e-chaos.sh, run-chaos-campaign.sh  Chaos end-to-end test and campaign
results/phase-01/ … phase-11/  Raw logs and measurement output per phase
docs/                          Architecture, ADRs, evaluation plan, evidence ledger, phase reports
.github/workflows/ci.yml       Linux CI: gcc/clang × 4 presets, clang-format, clang-tidy, lab integration
```

Directories for later modules are created only when those modules are implemented.

## Documentation
- [Project walkthrough](docs/project-walkthrough.md), [full write-up](docs/faulttwin-full-writeup.md), [resume bullets](docs/resume/resume-bullets.md), [interview prep](docs/resume/interview-prep.md)
- [Requirements and MVP boundaries](docs/architecture/requirements.md)
- [Architecture (target design)](docs/architecture/overview.md)
- [Acceptance criteria](docs/architecture/acceptance-criteria.md)
- [Dependencies](docs/architecture/dependencies.md)
- [ADRs](docs/adr/)
- [Metric definitions](docs/evaluation/metric-definitions.md), [baselines](docs/evaluation/baselines.md),
  [protocols](docs/evaluation/experiment-protocols.md), [targets](docs/evaluation/metric-targets.md),
  [verified results](docs/evaluation/verified-results.md),
  [limitations](docs/evaluation/limitations.md)
- [Evidence ledger](docs/resume/evidence-ledger.md)
- [Phase 1 report](docs/phase-reports/phase-01.md), [Phase 2 report](docs/phase-reports/phase-02.md),
  [Phase 3 report](docs/phase-reports/phase-03.md), [Phase 4 report](docs/phase-reports/phase-04.md),
  [Phase 5 report](docs/phase-reports/phase-05.md),
  [Phase 6 report](docs/phase-reports/phase-06.md), [Phase 9 report](docs/phase-reports/phase-09.md),
  [Phase 11 report](docs/phase-reports/phase-11.md)
- [HTTP API (OpenAPI)](docs/api/openapi.yaml)

## Development process and AI assistance

This project is designed, reviewed and owned by its sole author. An AI coding assistant is used for
implementation help, and every change is reviewed, built and committed by the author. Results are
reported only when measured.

## Licence

Not yet chosen. Third-party components keep their own licences (GoogleTest: BSD-3-Clause;
Google Benchmark: Apache-2.0; libpq and the PostgreSQL image: PostgreSQL Licence; Drogon: MIT;
Trantor: BSD-3-Clause; jsoncpp: MIT; Prometheus and Grafana images: Apache-2.0 and AGPL-3.0, used
as separate services only).
