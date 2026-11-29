# Verified Results

A row is added here only when a metric reaches status `MEASURED` with a raw artifact, commit SHA,
environment record and command, and it is marked `INDEPENDENTLY VERIFIED` only after someone other
than the implementer has reproduced it.

**Nothing here is independently verified.** The Phase 2 rows were measured by the AI
implementation assistant in one 4-vCPU Linux cloud container (Intel Xeon @ 2.10 GHz, shared host),
on the owner's commit `d65152f` plus uncommitted Phase 2 changes. Values are medians of 5
repetitions; the 95% bootstrap CIs and every raw run are in the artifacts.

| Metric ID | Configuration | Value (GCC 13.3) | Value (Clang 18.1) | Runs | Commit | Artifact | Status |
|---|---|---|---|---|---|---|---|
| ING-TPUT (baseline) | single thread, work=0 | 4.68M events/s | 5.13M events/s | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-TPUT (baseline) | single thread, work=4096 | 233.0k events/s | 176.2k events/s | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-TPUT / REL-THR | pipeline 2×4, capacity 16384, work=4096 | 800.3k events/s (3.43×) | 588.7k events/s (3.34×) | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-TPUT / REL-THR | best pipeline row, work=0 | 1.95M events/s (0.42×) | 2.14M events/s (0.42×) | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| REL-THR range | all 24 pipeline rows, work=0 / work=4096 | 0.09–0.42× / 0.94–3.50× | 0.10–0.42× / 0.94–3.46× | 5 each | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-SCALE | 2 / 4 / 8 consumers, work=4096 | 0.83–0.92 / 0.73–0.84 / 0.37–0.43 | 0.91–0.97 / 0.80–0.88 / 0.42–0.45 | 5 each | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-LAT-p99 | pipeline 1×4, capacity 1024, work=4096 | 1.76 ms | 2.20 ms | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| ING-LAT-p99 | worst row, capacity 16384, work=4096 | 83.7 ms | 103.1 ms | 5 | `d65152f` + uncommitted | `results/phase-02/benchmarks/{gcc,clang}/` | MEASURED (container) |
| Exp. 2 reduced: queue high-water | bounded (1024) vs unbounded, 200k events | 1,024 vs 188k | 1,024 vs 192k | 5 | `d65152f` + uncommitted | `overload-*.json` | MEASURED (container, reduced protocol) |
| Exp. 2 reduced: ING-MEM peak RSS | bounded block vs unbounded | 39.5 vs 43.3 MiB | 39.4 vs 43.2 MiB | 5 | `d65152f` + uncommitted | `overload-*.json` | MEASURED (container, reduced protocol) |
| ING-SUCC | block-policy runs | 100% | 100% | 310 per compiler | `d65152f` + uncommitted | `runs.csv` | MEASURED (container) |

## Phase 3 (PostgreSQL monitoring)

Measured by the AI assistant in one 4-vCPU Linux cloud container, with the 3-node lab, the
monitor and pgbench on the same host; GCC 13.3 Release; `f0624a4` + uncommitted Phase 3.
**Not independently verified; not run on macOS or in CI.**

| Metric ID | Configuration | Value | Runs | Artifact | Status |
|---|---|---|---|---|---|
| MON-SUCC | idle lab, 300 cycles × 3 nodes, 200 ms | 100 % (900/900) | 1 | `results/phase-03/collection/linux-x86_64-container/` | MEASURED (container) |
| MON-COV | as above | 100 % (16,503/16,503) | 1 | as above | MEASURED (container) |
| MON-OVH client | cycles 2–300 | CPU 1.73 ms mean / 2.26 ms p95 per cycle; wall 15.16 ms mean / 20.51 p95 / 28.65 p99 | 1 | `summary.md` | MEASURED (container) |
| MON-OVH server | pg_stat_statements, ft_monitor | 0.359 / 0.233 / 0.209 ms per cycle (primary / replica-1 / replica-2) | 1 | `idle-server.csv` | MEASURED (container) |
| MON-OVH throughput | pgbench 4 × 15 s, none / 1 s / 100 ms | 5446 / 5391 / 5249 tps mean (−1.0 % / −3.6 %), within noise | 3 each | `pgbench.csv` | MEASURED (container) |
| MON-FRESH | cycles 2–300 | 4.27 ms mean / 10.23 p95 / 13.47 p99 | 1 | `idle.jsonl.gz` | MEASURED (container) |

Phase 1 produced **functional test results** (pass/fail), not metrics. They are recorded in
`docs/phase-reports/phase-01.md` and `results/phase-01/`, not here.

## Phase 4 (features and anomaly detection)

Measured by the AI assistant in one 4-vCPU Linux cloud container, base `8f1dbb2` plus
uncommitted Phase 4 changes. **Not independently verified; not run on macOS or in CI.**
Detection quality is on deterministic **synthetic** scenarios only.

| Item | Configuration | Value | Artifact | Status |
|---|---|---|---|---|
| Tuned rules, test split | seeds 1001–1040, 120 episodes | P 100 %, R 99.2 %, F1 0.996, 0 false alerts | `results/phase-04/detection/linux-x86_64-container/summary.json` | MEASURED (synthetic) |
| Naive threshold, test split | same | P 88.5 %, R 91.7 %, F1 0.900, 1.86 false alerts/h | as above | MEASURED (synthetic) |
| k-NN distance, test split | train 1–20, thresholds 21–40 | P 94.7 %, R 90.0 %, F1 0.923, 0.22 false alerts/h | as above | MEASURED (synthetic) |
| Averaged perceptron, test split | same | P 86.0 %, R 40.8 %, F1 0.554 (CPU saturation and overload 0 detected) | as above | MEASURED (synthetic) |
| Shifted split (weaker faults) | seeds 2001–2040 | F1: rules 0.970, naive 0.749, k-NN 0.904, perceptron 0.638 | as above | MEASURED (synthetic) |
| Live stale-telemetry detection | `docker compose stop` of a replica, 1 s cycles | fired 3037–3046 ms after stop returned; resolved 6097–6125 ms after start | `results/phase-04/integration/` | MEASURED (container, 3 single runs) |
| Benchmarks (GCC / Clang Release, median of 5) | see phase report §16 | rule evaluation 143 / 141 ns; feature vector 5.0 / 3.5 µs; k-NN score 11.9 / 11.2 µs; perceptron 6.9 / 6.6 ns | `results/phase-04/benchmarks/{gcc,clang}/` | MEASURED (container) |

## Phase 5 (persistence, APIs and observability)

Run by the AI assistant in one 4-vCPU Linux cloud container, base `6209dee` plus uncommitted
Phase 5 changes. **Not independently verified. Owner-run on macOS: debug 342/342, integration 25/25. CI green (runs #10 and #11).** These are
functional results and one build-cost measurement. No API performance is claimed.

| Item | Configuration | Value | Artifact | Status |
|---|---|---|---|---|
| Integration suite with the meta-db | GCC debug, `FT_INTEGRATION=1` | 25/25 passed (8 lab, 16 meta-db, 1 daemon e2e on PostgreSQL) | `results/phase-05/integration/linux-x86_64-container.log` | TESTED (container) |
| Presets | GCC + Clang × debug, release, asan-ubsan, tsan | all 8 pass (342 tests; 344 in release); ASan, UBSan and TSan clean | `results/phase-05/{gcc,clang}/` | TESTED (container) |
| Phase 4 evaluation output after the refactor | GCC debug | 8/8 files byte-identical to `results/phase-04/detection/` | phase report §14 | TESTED (container) |
| Prometheus scrape and Grafana provisioning | Prometheus 3.5.0, Grafana 12.1.0, faulttwind on docker0 | `up` = 1; datasource health OK; dashboard provisioned | `results/phase-05/observability/linux-x86_64-container.txt` | TESTED (container) |
| Drogon build cost | release, fresh build dir, -j4, GCC 13.3 | 50.4 s (rest of the project 66.2 s, configure 8.0 s) | `results/phase-05/build-cost/linux-x86_64-container.txt` | MEASURED (1 run, container) |
| Meta-db memory | `docker stats` after the integration run | 39.8 MiB | phase report / ADR-0020 | MEASURED (1 sample) |

## Phase 6 (chaos engineering and datasets)

Run by the AI assistant in one 4-vCPU Linux cloud container, base `b4536a4` plus uncommitted
Phase 6 changes. **Not independently verified. Not run on macOS or in CI.** One campaign; the
values describe this lab on this host, not PostgreSQL in general.

| Item | Configuration | Value | Artifact | Status |
|---|---|---|---|---|
| Presets | GCC + Clang × debug, release, asan-ubsan, tsan | all 8 pass (466 tests; 468 in release); sanitizers clean | `results/phase-06/{gcc,clang}/` | TESTED (container) |
| Integration suite | GCC debug, `FT_INTEGRATION=1`, lab with Toxiproxy | 26/26 passed | `results/phase-06/integration/linux-x86_64-container.log` | TESTED (container) |
| Negative guard tests | unit | 32/32 refusals, nothing applied, audited | `Phase6/EachGuardRefuses.*` | TESTED |
| Scenario catalog | `faulttwin-chaos validate scenarios` | 37 files, 37 distinct configurations | `scenarios/` | TESTED |
| Campaign | 37 scenarios × 2 runs, 75 min 43 s | 74/74 valid; 72/74 matched predictions; 37/37 consistent repeats; 36 runs with a failure | `results/phase-06/datasets/campaign.json` | MEASURED (1 campaign, container) |
| Detection coverage, Phase 4 rules on the monitored path | same | steps 28/82 (34.1 %); episodes 20/36 (55.6 %); 0 baseline alerts | same, `index.csv` | MEASURED (1 campaign, container) |
| Recovery | same | 74/74 within criteria; median 1.0 s, max 15.4 s after the last revert | same | MEASURED (1 campaign, container) |
| Data integrity | same | 83,533 acknowledged writes, 0 lost; replicas converged and one primary in 74/74 | same | MEASURED (1 campaign, container) |

## Phase 9 (recovery evaluation, trimmed plan)

Computed by the AI assistant from the 74 committed Phase 6 runs (one Linux container lab
campaign), with `faulttwin-recovery` on `da972e4` + uncommitted Phase 9. The output is
recomputed and compared byte for byte by `cli.recovery_evaluation_reproduces`.
**Not independently verified.**

| Metric ID | Value | Runs | Artifact | Status |
|---|---|---|---|---|
| REC-IMPACT | 739.0 user-impact s in 36 of 74 runs | 74 | `results/phase-09/recovery/summary.json` | MEASURED (container lab) |
| REC-BLIND | 445.0 s (60.2%) before any alert; client-path network 184.0 s, all unalerted | 74 | as above | MEASURED (container lab) |
| MON-DETLAT | median 3.8 s, mean 6.8 s over 24 detected runs | 74 | as above | MEASURED (container lab) |
| REC-TTR | median 1.0 s, mean 1.1 s, max 15.4 s after the revert | 74 | as above | MEASURED (container lab) |
| REC-RTO / REC-RPO | 74/74 within 60 s; 74/74 with no acknowledged write lost | 74 | as above | MEASURED (container lab) |
| REC-UNSERVED | 5,579 of 57,860 writes (9.6%) | 74 | as above | MEASURED (container lab) |


## Phase 11 (final benchmark pass)

Measured by the AI assistant in one 4-vCPU Linux cloud container (Intel Xeon @ 2.10 GHz, shared
host), Clang 18.1 Release, on `5b55498` plus the uncommitted Phase 11 files. Medians of 5
repetitions (Google Benchmark) or 3 runs of 5 s (HTTP). Load generator and server on the same
host. **Not independently verified.** The owner's macOS numbers are in the Phase 11 report §16.6.

| Metric ID | Configuration | Value | Runs | Artifact | Status |
|---|---|---|---|---|---|
| API-HTTP-TPUT | faulttwind, 2 HTTP threads, 16 connections, `/healthz` / `/api/v1/nodes` | 94.8k / 68.7k requests/s | 3 each | `results/phase-11/benchmarks/linux-clang/http.jsonl` | MEASURED (container) |
| API-HTTP-LAT | as above, p50 / p99 / p99.9 | `/healthz` 148 µs / 511 µs / 1.72 ms; `/api/v1/nodes` 220 µs / 616 µs / 1.28 ms | 3 each | as above | MEASURED (container) |
| API-HTTP-LAT (1 connection) | `/healthz` / `/api/v1/nodes`, p50 | 41 µs / 51 µs | 3 each | as above | MEASURED (container) |
| API-HTTP-ERR | all 33 HTTP runs | 0 failed of 11,695,287 requests | 33 | as above | MEASURED (container) |
| API-INPROC | `ApiService::handle`, 10,000 incidents: get one / newest 50 | 4.2 µs / 143 µs | 5 | `api.json` | MEASURED (container) |
| API-INPROC (threads) | get one incident, 1 / 4 threads | 203k / 433k requests/s | 5 | `api.json` | MEASURED (container) |
| DET-COST | feature extraction + 5 rules, end to end | 3.3 µs per feature vector | 5 | `detection.json` | MEASURED (container) |
| ING-TPUT (final) | pipeline 2×4, capacity 1024, work=4096 vs baseline | 547k vs 167k events/s (3.27×) | 5 | `ingest.json` | MEASURED (container) |
| ING-TPUT (final, light) | as above, work=0 | 839k vs 4.94M events/s (0.17×) | 5 | `ingest.json` | MEASURED (container) |

macOS, run by the owner (Apple M5 Pro, 15 logical CPUs, AppleClang 21.0 Release, `5b55498` plus the
uncommitted Phase 11 files, same script and repetitions). Owner-run, **not independently
verified**. Artifact: `results/phase-11/benchmarks/macos-clang/`.

| Metric ID | Configuration | Value | Runs | Status |
|---|---|---|---|---|
| API-HTTP-TPUT | 2 HTTP threads, 16 connections, `/healthz` / `/api/v1/nodes` | 160.8k / 109.0k requests/s | 3 each | MEASURED (owner's Mac) |
| API-HTTP-LAT | as above, p50 / p99 / p99.9 | `/healthz` 99 µs / 158 µs / 247 µs; `/api/v1/nodes` 125 µs / 273 µs / 406 µs | 3 each | MEASURED (owner's Mac) |
| API-HTTP-ERR | all 33 HTTP runs | 0 failed of 16,050,143 requests | 33 | MEASURED (owner's Mac) |
| API-INPROC | get one / newest 50; get one on 4 threads | 5.0 µs / 129 µs; 480k requests/s | 5 | MEASURED (owner's Mac) |
| DET-COST | feature extraction + 5 rules | 1.5 µs per feature vector | 5 | MEASURED (owner's Mac) |
| ING-TPUT (final) | pipeline 2×4 / 4×8 vs baseline, work=4096 | 1.55M / 2.19M vs 435k events/s (3.57× / 5.04×) | 5 | MEASURED (owner's Mac) |
| ING-TPUT (final, light) | pipeline 2×4 vs baseline, work=0 | 3.24M vs 10.59M events/s (0.31×) | 5 | MEASURED (owner's Mac) |
