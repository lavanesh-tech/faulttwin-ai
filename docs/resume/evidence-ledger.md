# Business-Impact Evidence Ledger

Purpose: every quantitative claim that may ever appear in the README, a resume or an interview must
have a row here with its evidence. **As of Phase 3 the only MEASURED rows come from one cloud
container run by the AI assistant on uncommitted code. They are not independently verified and
should not be used in a resume until the owner reproduces them on a known commit.**

Statuses: `PLANNED` · `IMPLEMENTED` · `TESTED` · `MEASURED` · `INDEPENDENTLY VERIFIED` · `NOT RUN` ·
`FAILED`. A script or test existing does not make a metric `MEASURED`. `INDEPENDENTLY VERIFIED`
requires an actual independent reproduction.

Each row records: metric ID; business problem; engineering improvement; baseline value; improved
value; absolute difference; relative improvement; workload size; independent runs; environment;
command; commit SHA; raw artifact; status; limitations; potential resume wording.

| Metric ID | Business problem | Improvement | Baseline | Improved | Abs. diff | Rel. | Workload | Runs | Env | Command | Commit | Artifact | Status | Limitations | Possible wording |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| ING-TPUT / REL-THR (heavy work) | Monitoring capacity | Bounded pipeline, 2 producers × 4 consumers, capacity 16384, vs single thread; work=4096 | 233.0k events/s | 800.3k events/s | +567.3k events/s | 3.43× (+243%) | 1,000,000 synthetic events | 5 (+warm-up) | 4-vCPU cloud container, GCC 13.3, Release | `scripts/run-benchmarks.sh gcc` | `d65152f` + uncommitted Phase 2 | `results/phase-02/benchmarks/gcc/` | MEASURED (container only) | synthetic CPU-loop work; one of the best of 24 configurations at this work level, not the median configuration; Clang run in `…/clang/` | "Measured a 3.4× throughput gain over a single-threaded baseline for CPU-heavy events on 4 vCPUs" (only after the owner reproduces it) |
| ING-TPUT / REL-THR (light work) | Monitoring capacity | Same pipeline; work=0 | 4.68M events/s | 1.95M events/s (best configuration: 4 producers × 1 consumer, capacity 16384) | −2.73M events/s | 0.42× (−58%) | 1,000,000 | 5 | as above | as above | as above | as above | MEASURED (container only) | the pipeline is **slower** when per-event work is about 0.2 µs | must be reported next to the heavy-work row, never left out |
| ING-LAT-p99 | Processing delay | Bounded pipeline, 1 producer × 4 consumers, capacity 1024, work=4096 | N/A (the baseline has no queue) | 1.76 ms p99 (p50 1.09 ms) | — | — | 1,000,000 | 5 | as above | as above | as above | as above | MEASURED (container only) | with capacity 16384 and the block policy, p99 is 22–84 ms because the queue stays full (Little's law) | template only |
| ING-MEM / REL-MEM | Unbounded memory under overload | Bounded queue (capacity 1024) vs unbounded deque, one slow consumer | queue high-water 188k events; peak RSS 43.3 MiB | queue high-water 1,024 events; peak RSS 39.5 MiB | −3.8 MiB RSS | RSS −8.8%; queue depth −99.5% | 200,000 events | 5 per design, separate processes | as above | as above | as above | `overload-*.json` | MEASURED (reduced Exp. 2, container only) | RSS is dominated by the 200k-event input buffer, so it understates the queue difference; no memory cap; not the full protocol | template only |
| ING-SUCC | Lost work under overload | Explicit accounting | — | 100% of accepted events processed in every block-policy run; refused and evicted events counted and handed back in the reject/drop runs | — | — | as above | 310 GCC runs | as above | as above | as above | `runs.csv` (`invariant_ok`) | MEASURED (container only) | an accounting check, not a performance claim | template only |
| MON-SUCC | Blind spots during incidents | Collector with deadlines and reconnect | — | 100 % (900/900 node collections) | — | — | 300 cycles × 3 nodes, idle lab | 1 | 4-vCPU cloud container, lab on the same host, GCC 13.3 Release | `scripts/measure-collection.sh build/release 3` | `f0624a4` + uncommitted Phase 3 | `results/phase-03/collection/linux-x86_64-container/` | MEASURED (container only) | idle cluster only; outages are covered by integration tests, not this run | template only |
| MON-COV | Untrusted telemetry | Quality per reading | — | 100 % (16,503/16,503 applicable readings ok) | — | — | as above | 1 | as above | as above | as above | as above | MEASURED (container only) | healthy cluster; coverage under faults is tested, not measured | template only |
| MON-OVH (client) | Monitor cost | Single read-only transaction per node per cycle | — | 1.73 ms CPU per 3-node cycle (p95 2.26); cycle wall 15.2 ms mean, 20.5 ms p95 | — | — | 299 steady cycles | 1 | as above | as above | as above | `idle.jsonl.gz`, `summary.md` | MEASURED (container only) | first cycle 49 ms (connects); sequential collection | template only |
| MON-OVH (server) | Monitor cost on the database | as above | — | 0.36 ms (primary), 0.21–0.23 ms (replicas) server execution per cycle | — | — | 300 cycles | 1 | as above | as above | as above | `idle-server.csv` | MEASURED (container only) | pg_stat_statements time only (no parse, network, connection) | template only |
| MON-OVH (throughput) | Monitor slows the database | — | 5446 tps without monitor | 5391 tps at 1 s, 5249 tps at 100 ms | −55 / −197 tps | −1.0 % / −3.6 % | pgbench 4 clients × 15 s inserts | 3 interleaved per condition | as above | as above | as above | `pgbench.csv` | MEASURED (container only) | **within noise** (run spread 3.7–5.3 %); shared host | none: no claim beyond "no measurable impact at 1 s" |
| MON-FRESH | Acting on old data | Timestamp per snapshot | — | 4.3 ms mean, 10.2 ms p95, 13.5 ms p99 (report − collected_at) | — | — | 299 cycles | 1 | as above | as above | as above | `idle.jsonl.gz` | MEASURED (container only) | measures pipeline delay, not replication delay | template only |
| MON-DETLAT | Late outage detection | Deadline-bounded collection | — | stop: detected 9–13 ms after `docker compose stop` returned; pause: one 1 s deadline | — | — | single integration runs | 1 per run | Linux container | `scripts/run-integration-tests.sh` | `f0624a4` + uncommitted Phase 3 | `results/phase-03/integration/` | NOT RUN (as an experiment) | integration-test timings only, no ground-truth fault injection | template only |
| DET-F1 | Late or noisy alerts | ML predictor vs tuned rules | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| REL-FA | Alert fatigue | ML predictor vs tuned rules | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| DET-LEAD | Late warning | ML predictor | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| REL-DT | Downtime | Twin-assisted recovery | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| SIM-DT-MAPE | Trust in simulation | Calibrated twin | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| REC-UNSAFE | Unsafe failover | Safety filter + ABSTAIN | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| RPL-SUCC | Irreproducible incidents | Deterministic replay | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |
| Scenario count | Resilience coverage | Chaos framework | — | — | — | — | — | — | — | — | — | — | PLANNED | — | template only |

## Phase 1 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| Telemetry validation rejects every injected defect kind and accepts clean samples | TESTED | `tests/unit/synthetic_test.cpp`, `cli.ground_truth_matches` |
| Synthetic generator is deterministic per seed | TESTED | `cli.deterministic_output`, `SyntheticTest.SameSeedSameSequence` |
| Test suite clean under ASan+UBSan and TSan (GCC 13.3, Clang 18.1, Linux x86_64) | TESTED | `results/phase-01/*/asan-ubsan.log`, `tsan.log` |
| CI workflow green on GitHub | TESTED | run #1 on `b36a903`, 10/10 jobs: https://github.com/lavanesh-tech/faulttwin-ai/actions/runs/45714766090 |
| Build and test on macOS (debug, AppleClang 21) | TESTED (owner-run) | `results/phase-01/macos/appleclang-debug.log` |

These are correctness facts about a small foundation. They are not performance or business
results and should not be phrased as such.

## Phase 2 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| Bounded queue: every policy, timeout, cancellation and close path | TESTED | `tests/unit/bounded_queue_test.cpp` |
| Exactly-once delivery or hand-back with 4 producers × 4 consumers, every policy | TESTED | `tests/unit/queue_stress_test.cpp` |
| Pipeline policies, shutdown deadline, hand-back of abandoned work | TESTED | `tests/unit/pipeline_test.cpp` |
| All tests clean under TSan and ASan+UBSan, GCC 13.3 and Clang 18.1 (Linux) | TESTED | `results/phase-02/{gcc,clang}/`, `results/phase-02/tsan-repeat/` |
| Baseline and pipeline give identical disposition counts on the same input | TESTED | `BaselineTest.MatchesThePipelineOnTheSameInput` |
| Phase 2 build and tests on macOS (debug 114/114, release 115/115, AppleClang 21) | TESTED (owner-run) | `results/phase-02/macos/appleclang-{debug,release}.ctest.log` |
| Phase 2 CI run (`3539c5c`) | TESTED (CI) | GitHub Actions `ci` run #3, green, 4m 59s |

## Phase 3 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| Lab cluster: primary + 2 streaming replicas, PostgreSQL 17.12 pinned by digest | TESTED (Linux container) | `LabClusterTest.Topology` |
| `ft_monitor` cannot write, create, read application data, read files or change configuration | TESTED (live server) | `MonitoringRoleIsReadOnlyAndLeastPrivileged` |
| Stopped replica reported down with every metric missing, then healthy after restart | TESTED (Linux container) | `StoppedReplicaIsDetectedAsDownAndRecovers` |
| Frozen replica costs one client deadline, no hang | TESTED (Linux container) | `PausedReplicaTimesOutInsteadOfHanging` |
| Missing / stale / invalid / not-applicable kept apart from healthy values | TESTED | `tests/unit/collectors/` |
| No password in argv, logs, JSON output or `postgresql.auto.conf` | CHECKED | replica entrypoint guard, `cli.monitor_requires_password` |
| Phase 3 on macOS (debug 179/179, integration 7/7, AppleClang, libpq 19.0) | TESTED (owner-run) | `results/phase-03/integration/macos-arm64.log` |
| Phase 3 CI run (`6e23c81`, including the lab integration job) | TESTED (CI) | GitHub Actions `ci` run #6, green, 5m 17s |

## Phase 4 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| Welford window statistics within 1e-9 of an exact rational reference (golden fixture) | TESTED | `tests/unit/features/rolling_window_test.cpp`, `scripts/features-reference.py` |
| Feature schema `faulttwin.features.v1` fingerprint pinned; vectors of another schema refused | TESTED | `FeatureExtractorTest.*`, `RuleEngineTest.*` |
| Rules: sustain, hysteresis, cooldown, three-valued missing data, escalation, stale telemetry | TESTED | `tests/unit/detection/rule_engine_test.cpp` |
| Live lab: stopped replica raises `telemetry_stale`, resolves after restart | TESTED (Linux container) | `LabDetectionTest.StoppedReplicaRaisesStaleTelemetryAndResolves`, `results/phase-04/integration/` |
| Detection evaluation byte-identical across GCC/Clang and debug/release | TESTED (Linux container) | `cli.detect_deterministic`; `cmp` of all 8 output files (phase report §14) |
| Phase 4 on macOS (debug 246/246, integration 8/8, evaluation byte-identical to Linux) | TESTED (owner-run) | `results/phase-04/integration/darwin-arm64.log` |
| Phase 4 CI run (`34879bf`, including the byte-for-byte detection reproduction step) | TESTED (CI) | GitHub Actions `ci` run #8, green, 6m 4s |
| k-NN and perceptron: exact scoring, deterministic training, no train/tune/test overlap | TESTED | `tests/unit/detection/learned_test.cpp`, `cli.detect_rejects_overlapping_splits` |

## Phase 5 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| Incident store contract (11 cases) passes on the memory store and on PostgreSQL | TESTED (Linux container) | `tests/unit/storage/incident_store_contract.hpp`, `results/phase-05/integration/` |
| Meta-db: idempotent migrations, newer schema refused, one-open-incident index, least-privilege role | TESTED (Linux container) | `tests/integration/metadb_test.cpp` |
| Store outage: detections kept in order and replayed; bounded queue drops are counted | TESTED | `RecorderTest.*` |
| `/api/v1` validation, auth, error format, request ids, readiness | TESTED | `tests/unit/api/api_service_test.cpp` |
| `faulttwind` over real HTTP, memory and PostgreSQL stores, clean SIGTERM exit | TESTED (Linux container) | `scripts/e2e-faulttwind.sh`, `e2e.faulttwind_synthetic`, `integration.faulttwind_metadb` |
| Prometheus scrapes `faulttwind`; Grafana datasource and dashboard provisioned | TESTED (Linux container) | `results/phase-05/observability/linux-x86_64-container.txt` |
| Drogon build cost: 50.4 s on 4 vCPUs | MEASURED (1 run, container) | `results/phase-05/build-cost/linux-x86_64-container.txt` |
| Phase 5 on macOS (debug 342/342, integration 25/25, AppleClang) | TESTED (owner-run) | `results/phase-05/integration/darwin-arm64.log` |
| Phase 5 CI runs (#10 on `3548ec2`, #11 on `c96a6c4`) | TESTED (CI, green) | owner's GitHub Actions screenshot |

## Phase 6 functional evidence (not resume metrics)

| Item | Status | Evidence |
|---|---|---|
| 37 scenario files, 37 distinct configurations, all ten Module G fields | TESTED | `scenarios/`, `faulttwin-chaos validate` |
| Each of the 11 guards refuses when it fails (32 cases) | TESTED | `Phase6/EachGuardRefuses.*` |
| `ft-faultctl` refuses outside the lab and for non-lab targets over real HTTP; faults auto-revert | TESTED (Linux container) | `integration.chaos_e2e` |
| Campaign: 74 runs, 72 matched predictions, 37/37 consistent repeats | MEASURED (1 campaign, container) | `results/phase-06/datasets/campaign.json` |
| Phase 4 rules on real faults: steps 28/82, episodes 20/36, 0 baseline alerts | MEASURED (1 campaign, container) | same |
| No acknowledged write lost in 74 runs (83,533 writes) | MEASURED (1 campaign, container) | `index.csv` |
| Phase 6 on macOS | NOT RUN | |
| Phase 6 CI | NOT RUN | |

## Phase 4 (detection on synthetic scenarios)

Measured by the AI assistant in one 4-vCPU Linux cloud container, GCC 13.3 Release, base
`8f1dbb2` plus uncommitted Phase 4 changes. **Synthetic scenarios only: these numbers describe
the generator, not real PostgreSQL faults. They are not Experiment 3 and are not resume metrics.**
Test split = seeds 1001–1040 (120 episodes), shifted = 2001–2040 (weaker faults, 120 episodes).

| Detector | Split | Precision | Recall | F1 | False alerts/h | Latency p50 / p95 | Status |
|---|---|---|---|---|---|---|---|
| Tuned rules | test | 100.0 % | 99.2 % | 0.996 | 0.00 | 3 / 33 s | MEASURED (synthetic) |
| Naive threshold | test | 88.5 % | 91.7 % | 0.900 | 1.86 | 1 / 30 s | MEASURED (synthetic) |
| k-NN distance | test | 94.7 % | 90.0 % | 0.923 | 0.22 | 16 / 37 s | MEASURED (synthetic) |
| Averaged perceptron | test | 86.0 % | 40.8 % | 0.554 | 0.29 | 11 / 42 s | MEASURED (synthetic) |
| Tuned rules | shifted | 100.0 % | 94.2 % | 0.970 | 0.00 | 3 / 30 s | MEASURED (synthetic) |
| Naive threshold | shifted | 84.1 % | 67.5 % | 0.749 | 1.45 | 3 / 39 s | MEASURED (synthetic) |
| k-NN distance | shifted | 95.4 % | 85.8 % | 0.904 | 0.18 | 22 / 39 s | MEASURED (synthetic) |
| Averaged perceptron | shifted | 88.2 % | 50.0 % | 0.638 | 0.29 | 5 / 31 s | MEASURED (synthetic) |

Artifact: `results/phase-04/detection/linux-x86_64-container/`. DET-F1 / DET-LEAD (Experiment 3)
stay PLANNED until Phase 6 data and the Phase 7 model exist.

## Phase 9 — Recovery evaluation (from the recorded Phase 6 runs)

| Metric ID | Business problem | Improvement | Baseline | Improved | Abs. diff | Rel. | Workload | Runs | Env | Command | Commit | Artifact | Status | Limitations | Possible wording |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| REC-BLIND | Incidents nobody is alerted to | Measured, not improved | — | 445.0 of 739.0 user-impact s before any alert (60.2%) | — | — | 37 scenarios × 2, 20 writes/s | 74 | Linux container lab, 1 campaign | `faulttwin-recovery results/phase-06/datasets <out>` | `da972e4` + uncommitted Phase 9 | `results/phase-09/recovery/` | MEASURED (container lab) | one lab and one campaign; detection = Phase 4 rules | "Built a recovery evaluator over 74 chaos runs and found that 60% of user-impact time raised no alert; client-path network faults were never detected" (only after the owner reproduces it) |
| MON-DETLAT | Time to detect | Measured | — | median 3.8 s, mean 6.8 s (24 detected runs) | — | — | as above | 74 | as above | as above | as above | as above | MEASURED (container lab) | node failures ~3.5 s; replication faults ~16 s | template only |
| REC-TTR | Recovery time | Measured | — | median 1.0 s, max 15.4 s after the fault is removed | — | — | as above | 74 | as above | as above | as above | as above | MEASURED (container lab) | database self-recovery after a scheduled revert; no failover, no operator | must not be called MTTR |
| REC-RTO / REC-RPO | Recovery objectives | Measured | — | RTO (60 s) met 74/74; RPO = 0 met 74/74 | — | — | as above | 74 | as above | as above | as above | as above | MEASURED (container lab) | lab faults only | "validated RTO/RPO compliance across 74 chaos runs" (after reproduction) |
| REC-UNSERVED | Lost business transactions | Measured | — | 5,579 of 57,860 writes after the first fault not served (9.6%) | — | — | as above | 74 | as above | as above | as above | as above | MEASURED (container lab) | unserved = offered − acknowledged; none of the acknowledged writes was lost | template only |

## Phase 11 — Final benchmark pass

| Metric ID | Business problem | Improvement | Baseline | Improved | Abs. diff | Rel. | Workload | Runs | Env | Command | Commit | Artifact | Status | Limitations | Possible wording |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| API-HTTP-TPUT | On-call API must answer during incidents | Measured | — | 94.8k requests/s (`/healthz`), 68.7k (`/api/v1/nodes`) at 16 connections, 2 HTTP threads | — | — | closed loop, 5 s after 1 s warm-up | 3 per configuration | 4-vCPU Linux container, Clang 18 Release, client on the same host | `scripts/run-final-benchmarks.sh clang` | `5b55498` + uncommitted Phase 11 | `results/phase-11/benchmarks/linux-clang/` | MEASURED (container only) | loopback, no TLS, in-memory store, closed loop (coordinated omission) | "Benchmarked the C++ HTTP API at ~69k requests/s with sub-millisecond p99 on 4 vCPUs, with zero failed requests across 11.7M" (only after the owner reproduces it) |
| API-HTTP-LAT | Slow answers during incidents | Measured | — | p99 0.51 ms (`/healthz`), 0.62 ms (`/api/v1/nodes`) at 16 connections; p50 41-51 µs at 1 connection | — | — | as above | 3 | as above | as above | as above | `http.jsonl` | MEASURED (container only) | as above | template only |
| API-INPROC | API cost per request | Measured | — | 4.2 µs per incident read, 143 µs for the newest 50 of 10,000; 433k reads/s on 4 threads | — | — | 10,000-incident in-memory store | 5 | as above | as above | as above | `api.json` | MEASURED (container only) | excludes the network and framework | template only |
| DET-COST | Monitoring cost per node | Measured | — | 3.3 µs per feature vector (90 features + 5 rules), about 300k vectors/s per core | — | — | 900 s synthetic scenario, 3 nodes | 5 | as above | as above | as above | `detection.json` | MEASURED (container only) | synthetic scenario | "Feature extraction and rule evaluation cost ~3.3 µs per node per tick, so one core keeps up with about 300k nodes sampled every second (detection only)" (after reproduction) |
| API-LOG-COST | Observability overhead | Measured trade-off | 81.2k requests/s without access log | 68.7k requests/s with the access log | −12.5k requests/s | −15% | `/api/v1/nodes`, 16 connections | 3 each | as above | as above | as above | `http.jsonl` | MEASURED (container only) | the log is formatted but written to /dev/null | template only |
| HARDEN-REGISTRY | Lock contention in metrics | `std::shared_mutex` for series lookup | 491k reads/s at 4 threads | 467k reads/s at 4 threads | −24k | within noise, no gain | API bench, 1-8 threads | 5 each | GCC 13 Release, container | see report §16.5 | as above | `results/phase-11/hardening/` | MEASURED, change reverted | shared host noise | "Rejected an optimization after before/after measurement showed no gain" (interview story) |

Owner's Mac (Apple M5 Pro, AppleClang 21 Release, same script, `results/phase-11/benchmarks/macos-clang/`),
MEASURED (owner-run, not independently verified):

| Metric ID | Value on the owner's Mac | Possible wording |
|---|---|---|
| API-HTTP-TPUT / LAT | 109.0k requests/s on `/api/v1/nodes` and 160.8k on `/healthz` at 16 connections, p99 0.27 / 0.16 ms, 0 failed of 16.05M | "Load-tested the C++ HTTP API at 100k+ requests/s with sub-millisecond p99 and zero failed requests across 16M" |
| DET-COST | 1.5 µs per feature vector (features + rules) | "Detection costs 1.5 µs per node per tick" |
| ING-TPUT (final) | 5.04× (4×8) and 3.57× (2×4) over one thread for CPU-heavy events; 0.31× for near-zero work | "Built a bounded multi-producer pipeline with 5× the throughput of a single thread for CPU-heavy events (and measured where it is slower)" |
| API-LOG-COST | access log costs 22% of `/api/v1/nodes` throughput (109.0k vs 139.1k) | template only |

## Phase 12 — Resume claims and where each number comes from

Re-checked on 2026-11-29 against the files at `19a5105`. A claim appears in
[`resume-bullets.md`](resume-bullets.md) only if it has a row here.

| Resume claim | Value | Source file and field | Environment | Status |
|---|---|---|---|---|
| Acknowledged writes lost | 0 of 83,533, 74/74 runs | `results/phase-06/datasets/index.csv`: sum of `acked`; `no_acknowledged_write_lost` = 1 in all 74 rows | Linux container lab, 1 campaign | MEASURED |
| Chaos scenarios and runs | 37 scenarios, 74 runs, 72/74 matched predictions | `results/phase-06/datasets/campaign.json`: `scenario_files`, `runs`, `runs_matching_expected` | same | MEASURED |
| Fault types, safety guards | 13 fault kinds, 11 guards | ADR-0023, `Phase6/EachGuardRefuses.*` tests | code | TESTED |
| Recovery target met | RTO (60 s) 74/74; median 1.0 s, max 15.4 s after revert | `results/phase-09/recovery/summary.json`: `rto_met_runs`, `median_ttr_s` 0.996, `max_ttr_s` 15.427 | same | MEASURED |
| Unalerted user impact | 445.0 of 739.0 s (60.2%) | `summary.json`: `undetected_impact_s` 445.047, `impact_s` 739.0 | same | MEASURED |
| Client-side network faults never detected | 184.0 s impact, 0 impact runs detected | `results/phase-09/recovery/by-category.csv`: row `network` | same | MEASURED |
| API throughput and latency | 109.0k req/s on `/api/v1/nodes`, p99 272.9 us (16 connections) | `results/phase-11/benchmarks/macos-clang/summary.md` section 4 | Owner's Mac, Apple M5 Pro, AppleClang 21 Release | MEASURED (owner-run) |
| API failures | 0 failed of 16,050,143 | `macos-clang/http.jsonl`: sum of `ok` + `errors` + `non_200` over 33 runs; `errors` + `non_200` = 0 | same | MEASURED (owner-run) |
| Ingest speed-up | 5.04x (2.19M vs 434.82k events/s, 4 x 8, work=4096); 0.31x at work=0 | `macos-clang/summary.md` section 1 | same | MEASURED (owner-run) |
| Tests and sanitizers | 477 (481 in release) on GCC 13 and Clang 18, all 4 presets incl. ASan+UBSan and TSan; 477 AppleClang 21 debug | `results/phase-11/{gcc,clang}/*.log`, `results/phase-11/macos/appleclang-debug.ctest.log` | Linux container, owner's Mac | TESTED |
| CI | run #16 on `eed7cb2` green | `docs/PROGRESS.md` | GitHub Actions | TESTED |
| Code size | about 24,300 lines in `src/` + `include/`, about 8,900 in `tests/` | `git ls-files` of `.cpp`/`.hpp` piped to `wc -l` | `19a5105` | COUNTED |

Not claimed anywhere: ML or prediction (Phase 7 dropped), downtime reduction (no recovery policy
was compared), production use, independent verification.
