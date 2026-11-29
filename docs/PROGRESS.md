# FaultTwin AI — Progress Tracker

Phases follow the owner's master specification, trimmed on 2026-11-29. Statuses: Not started · In progress ·
In review (awaiting owner approval) · Complete · Dropped. A phase is **Complete** only after its acceptance
criteria (`docs/architecture/acceptance-criteria.md`) are verified with saved output **and** the owner
approves it after technical review.

| # | Phase | Status | Notes |
|---|---|---|---|
| 0 | Architecture and evaluation design | Complete | Docs in `docs/architecture/`, `docs/adr/`, `docs/evaluation/` |
| 1 | C++20 engineering foundation | Complete | Commits `3223488`, `b36a903`. Linux: GCC + Clang, 4 presets pass. macOS debug passes. CI green (run #1) |
| 2 | Concurrent telemetry ingestion | Complete | Commits `3539c5c`, `f0624a4`. Approved by the owner; criterion 2.11 (full Experiment 2) deferred to Phase 11. Linux: GCC + Clang, 4 presets pass, TSan clean. macOS debug + release pass (AppleClang 21). CI green (run #3). Benchmarks measured in a cloud container only |
| 3 | PostgreSQL monitoring | Complete | Commits `09d2e74`, `6e23c81`. Approved by the owner. macOS (owner): debug 179/179, integration 7/7. CI green (run #6). Collection measured in a cloud container only |
| 4 | Time-series features and anomaly detection | Complete | Commits `34879bf`, `6209dee`. Approved by the owner. Linux container: GCC + Clang, 4 presets pass (246/248 tests), 8/8 integration tests. Rules, naive baseline, k-NN and perceptron evaluated on synthetic scenarios only. macOS (owner): debug 246/246, integration 8/8. CI green (run #8) |
| 5 | Persistence, APIs and observability | Complete | Commits `3548ec2`, `c96a6c4`, `b4536a4`. Approved by the owner. Linux container: 4 presets × GCC/Clang pass (342/344 tests), sanitizers clean, integration 25/25. macOS (owner): debug 342/342, integration 25/25. CI green (runs #10, #11). gRPC deferred (ADR-0022) |
| 6 | Chaos engineering and dataset generation | Complete | Commit `da972e4`. Linux container: 4 presets × GCC/Clang pass (466/468 tests), sanitizers clean, integration 26/26; campaign 37 scenarios × 2 runs, 72/74 matched predictions, all invariants held. macOS (owner): debug 466/466, integration 26/26. CI green (run #13) |
| 7 | ML training and native C++ inference | Dropped | Dropped by the owner on 2026-11-29 (software engineering focus, trimmed plan; ADR-0025) |
| 8 | Custom digital twin | Dropped | Dropped by the owner on 2026-11-29 (trimmed plan, SWE focus; ADR-0026) |
| 9 | Recovery evaluation and ranking | Complete | Trimmed plan: detection and recovery per fault type from the Phase 6 runs (`faulttwin-recovery`). Commits `7bfbe3a`, `5b55498`. Approved by the owner. Linux container: 4 presets × GCC/Clang pass (476/478). macOS (owner): debug 476/476. CI green (run #15; #14 cancelled, superseded by #15) |
| 10 | AI explanations and dashboard | Dropped | Dropped by the owner on 2026-11-29, including the one-page incident summary (ADR-0026) |
| 11 | Performance optimization and hardening | In review | Trimmed plan: one benchmark pass over ingest, detection, the API and faulttwind over HTTP (`scripts/run-final-benchmarks.sh`). Commit `eed7cb2`. Linux container and the owner's Mac (debug 477/477) measured. CI green (run #16) |
| 12 | Portfolio, documentation and interview preparation | In review | Trimmed plan: `docs/project-walkthrough.md`, `docs/resume/resume-bullets.md`, `docs/resume/interview-prep.md`, evidence ledger Phase 12 section. Every resume number re-checked against the result files |

## Phase log

### 2026-11-29 — Phase 12 submitted for review
- Written: a plain-language walkthrough of Phases 0 to 11 (`docs/project-walkthrough.md`),
  resume bullets (`docs/resume/resume-bullets.md`), interview prep
  (`docs/resume/interview-prep.md`) and a Phase 12 section in the evidence ledger that maps every
  resume number to its result file and field.
- Re-checked: 0 of 83,533 acknowledged writes lost (index.csv), 74 runs and 72 matches
  (campaign.json), 445.047 of 739.0 impact seconds unalerted and median recovery 0.996 s
  (summary.json), 109.0k req/s and 0 failed of 16,050,143 (macos-clang), 477 tests in every
  Phase 11 log.
- No code changed.
- Waiting on: owner approval of Phase 11 (11.7) and owner review of Phase 12.

### 2026-11-29 — Phase 9 approved; simulator and AI summary dropped; Phase 11 submitted for review
- The owner approved Phase 9 ("next") and confirmed dropping Phase 8 (replay simulator) and the
  one-page AI incident summary (Phase 10), so only this benchmark pass and Phase 12 remain
  (ADR-0026).
- Implemented: `faulttwin_api_bench` (API in process, 10,000 incidents, 1-8 threads),
  `faulttwin_http_load` (loopback keep-alive load generator), `scripts/run-final-benchmarks.sh`
  and its summarizer, one metrics concurrency test.
- Measured (assistant, Linux container, Clang 18 Release): faulttwind 94.8k requests/s on
  `/healthz` and 68.7k on `/api/v1/nodes` at 16 connections (p99 0.51 / 0.62 ms), 0 failed of
  about 11.7M; incident read 4.2 µs in process; detection 3.3 µs per feature vector; pipeline
  3.3× baseline at heavy work, slower at light work; access log costs about 15% of HTTP throughput.
- Hardening: a shared lock in the metrics registry was tried, showed no gain with 5 repetitions,
  and was reverted (report §16.5). No production code changed.
- Mac (owner, 2026-11-29, Apple M5 Pro, AppleClang 21): debug 477/477; same benchmark pass,
  for example 109.0k requests/s on `/api/v1/nodes` at 16 connections (p99 0.27 ms), 0 failed of
  16.05M, and a 5.0× ingest speed-up at 4 × 8 for heavy work.
- Owner pushed `eed7cb2`. CI run #16 green (10m 10s). CI run #15 on `5b55498` green (12m 35s);
  run #14 on `7bfbe3a` was cancelled by `cancel-in-progress` when #15 started.
- Waiting on: owner approval (11.7).
- Report: `docs/phase-reports/phase-11.md`.

### 2026-11-29 — Plan trimmed; Phase 7 dropped; Phase 9 (recovery evaluation) submitted for review
- The owner approved Phase 6 ("next") and trimmed the rest of the plan: Phase 7 (ML) is dropped
  (software engineering focus); the recovery evaluation comes next; the simulator, a one-page
  incident summary instead of the Phase 10 dashboard, one benchmark pass and the resume and
  interview pack follow in trimmed form.
- Implemented: `faulttwin::eval` (dataset loader, incident timelines) and `faulttwin-recovery`;
  ADR-0025; five REC-* metric definitions. Removed the empty file `main` committed in `da972e4`.
- Verified (assistant, Linux container): 4 presets × GCC/Clang pass (476/478), sanitizers clean; clang-tidy and clang-format clean on the new files.
- Measured (74 recorded Phase 6 runs): 36 runs with user impact, 20 of them alerted; 445 of 739
  user-impact seconds (60.2%) before any alert; client-path network faults 184 s, none alerted;
  median time to detect 3.8 s; median time to recover after the revert 1.0 s (max 15.4 s);
  RTO 74/74; RPO = 0 74/74; 9.6% of writes after the first fault not served.
- Mac (owner, 2026-11-29): debug 476/476 (AppleClang), including `cli.recovery_evaluation_reproduces`, so the results are byte-identical on macOS and Linux; lab integration tests skipped (no lab code changed). Owner pushed `7bfbe3a`.
- Not run yet: CI on `7bfbe3a`. Experiments 4 and 8 (recovery policies, safety) not in the trimmed plan.
- Report: `docs/phase-reports/phase-09.md`.

### 2026-11-28 — Phase 5 approved; Phase 6 submitted for review
- The owner approved Phase 5 and authorised Phase 6 ("next"), after pushing `3548ec2`,
  `c96a6c4` and `b4536a4`.
- Implemented: `faulttwin_faults` and `ft-faultctl` (13 fault kinds, 11 guards, audit log,
  reaper, reconciliation; Docker and Toxiproxy backends), Toxiproxy 2.12.0 in the lab with the
  replicas streaming through it, `faulttwin_chaos` and `faulttwin-chaos` (scenarios, seeded load
  generator, oracle and monitored telemetry, labels, recovery, integrity, manifests), 37
  scenarios, the campaign script. ADR-0023 and ADR-0024 added.
- Verified (assistant, Linux container): 4 presets × GCC/Clang pass (466/468), sanitizers
  clean; integration 26/26; clang-format and clang-tidy clean; Phase 4 output byte-identical.
- Measured (1 campaign, container, 74 runs): 72/74 outcomes matched predictions; 37/37
  scenarios consistent across repeats; step detection 28/82, episode detection 20/36, no
  baseline alerts; recovery 74/74; no acknowledged write lost in any run.
- Findings: client-path, partitioned-replica and resource faults are not detected by the
  Phase 4 rules; one prediction was wrong in both runs. Report §12.
- Mac (owner, 2026-11-29): replicas on pre-Phase-6 volumes failed to start (entrypoint port rewrite bug); fixed, then debug 466/466, integration 26/26, quick chaos run matched. Owner pushed `da972e4`.
- Not run: sanitizers on the integration test and campaign. CI run #13 on `da972e4` green (13m 8s), seen in the owner's GitHub Actions screenshot.
- Approved by the owner on 2026-11-29 ("next").
- Report: `docs/phase-reports/phase-06.md`.

### 2026-11-28 — Phase 4 approved; Phase 5 submitted for review
- The owner approved Phase 4 and authorised Phase 5 ("next").
- Implemented:
  - `faulttwin_core`: bounded JSON parser and writer, time conversion, JSON-lines logger with
    redaction;
  - `faulttwin_observability`: Prometheus registry with bounded cardinality;
  - `faulttwin_storage`: incident model, memory and PostgreSQL stores, recorder with an ordered
    retry queue;
  - `faulttwin_api`: `/api/v1`, health, readiness and metrics;
  - `faulttwind`: monitor loop, recorder and Drogon v1.9.9.
- Lab additions: the meta-db service, and opt-in Prometheus and Grafana. ADR-0019 to ADR-0022
  added. ADR-0003 and ADR-0004 updated.
- gRPC deferred: no telemetry crosses a process boundary yet (ADR-0022).
- Verified (assistant, Linux container):
  - GCC + Clang, 4 presets pass (342/344 tests), sanitizers clean;
  - integration 25/25 with `FT_INTEGRATION=1`;
  - clang-format and clang-tidy clean;
  - Phase 4 evaluation output still byte-identical;
  - Prometheus scrape and Grafana provisioning checked.
- Measured: Drogon adds 50.4 s of build time on 4 vCPUs (1 run).
- Owner-run on the Mac (after building Trantor without TLS, because it fails against OpenSSL 4.x): debug 342/342, integration 25/25.
- Owner pushed `3548ec2` and `c96a6c4` (Trantor TSan suppression). CI run #10 on `3548ec2` green (8m 18s) and run #11 on `c96a6c4` green (8m 17s), seen in the owner's GitHub Actions screenshot.
- Not run: API load and latency.
- Approved by the owner on 2026-11-28 ("next").
- Report: `docs/phase-reports/phase-05.md`.

### 2026-11-26 — Phase 3 approved; Phase 4 submitted for review
- The owner approved Phase 3 and authorised Phase 4 ("next"). During Phase 4 the owner also
  asked for a k-NN and a "perception" detector, read as a perceptron (ADR-0018).
- Implemented: `faulttwin_features` (event-time windows, Welford, versioned schema
  `faulttwin.features.v1`, adapters), `faulttwin_detection` (rules with sustain, hysteresis,
  cooldown, three-valued logic, escalation, stale telemetry; synthetic scenarios with ground
  truth; scoring and tuning; k-NN distance and averaged-perceptron detectors),
  `faulttwin-detect`, `faulttwin-monitor --detect`. ADR-0016, 0017 and 0018 added.
- Fixed in Phase 3 code: replica lag age used `now()` (transaction start), giving a negative
  age on a fresh lab; now `clock_timestamp()`. The topology test waits up to 10 s on a fresh lab.
- Verified (assistant, Linux container): 4 presets × GCC/Clang pass; integration 8/8 under GCC
  debug and GCC/Clang ASan; clang-format and clang-tidy clean; evaluation output byte-identical
  across compilers and build types.
- Measured (synthetic scenarios only), test split F1: tuned rules 0.996, naive 0.900, k-NN
  0.923, perceptron 0.554. Details in the Phase 4 report §12 and §16.
- Owner ran Phase 4 on the Mac (Apple Silicon, AppleClang, libpq 19.0): integration 8/8, `faulttwin-detect evaluate` output byte-identical to Linux. Debug ctest 245/246: the golden-hash test hashed the raw `system_clock` tick count (ns in libstdc++, µs in libc++). Fixed in the test (hash nanoseconds); Mac re-run: debug 246/246.
- Owner committed and pushed `34879bf` (Phase 4). CI run #8 on `34879bf` green (6m 4s, seen in the owner's GitHub Actions screenshot), including the step that reproduces the committed detection results byte for byte.
- Not run: real fault injection (Phase 6).
- Waiting on: owner review and approval (criterion 4.14). Phase 5 not started.
- Report: `docs/phase-reports/phase-04.md`.

### 2026-11-26 — Phase 2 approved; Phase 3 submitted for review
- The owner approved Phase 2 (`f0624a4`, CI green) and authorised Phase 3. Criterion 2.11 (full
  Experiment 2) is deferred to Phase 11.
- Implemented: Compose lab (PostgreSQL 17.12 digest-pinned, primary + 2 async streaming replicas
  with slots), least-privilege `ft_monitor` role, `faulttwin_collectors` (quality model, LSN,
  PostgreSQL snapshots, rates, topology, procfs resources), libpq adapter with client deadlines,
  `faulttwin-monitor` CLI, integration tests, measurement scripts. ADR-0014 and ADR-0015 added.
- Verified (assistant, Linux container): see the Phase 3 report §14–15; 7/7 integration tests pass
  against the lab, including a stopped and a paused replica.
- Measured (assistant, cloud container only): 100 % collection success and coverage; steady cycle
  15.2 ms mean / 20.5 ms p95 for 3 nodes; client CPU 1.7 ms per cycle; pgbench impact within noise.
- Not run: macOS, CI with the new workflow, TLS, independent reproduction, MON-DETLAT experiment.
- Owner ran Phase 3 on the Mac: owner-run on Apple Silicon, AppleClang, libpq 19.0 (Homebrew), Docker 29.6.2 / Compose v5.3.1: debug 179/179 (5 lab tests skipped), integration 7/7, monitor 3 cycles 100 % success. Host CPU/memory/load are `missing` on macOS (no procfs), as designed. Fixed afterwards: a duplicate `libfaulttwin_collectors.a` on the unit-test link line (Apple ld warning).
- Owner committed and pushed `09d2e74` (Phase 3) and `6e23c81` (macOS record, link fix). CI run #6 on `6e23c81` green (5m 17s, seen in the owner's GitHub Actions screenshot); run #5 on `09d2e74` stopped after 1m 38s with a grey "!" status, most likely cancelled when #6 started (not confirmed).
- Waiting on: owner approval (criterion 3.16). Phase 4 not started.
- Report: `docs/phase-reports/phase-03.md`.

### 2026-11-25 — Phase 1 approved; Phase 2 submitted for review
- The owner approved Phases 0 and 1 and authorised Phase 2 ("next").
- Implemented: `faulttwin_concurrency` (`BoundedQueue<T>` with block / reject-newest /
  drop-oldest, timeouts, `stop_token` cancellation, close/drain, `pop_batch`; `UnboundedQueue<T>`
  reference), `faulttwin_ingest` (`NodeOrderTracker`, `EventProcessor`, `IngestPipeline` with
  `std::jthread` consumers and drain-deadline shutdown, single-threaded baseline), Google Benchmark
  suite and result scripts. ADR-0006 accepted; ADR-0012 and ADR-0013 added.
- Verified (assistant, Linux container): all tests pass in debug, release, asan-ubsan and tsan with
  GCC 13.3 and Clang 18.1; TSan stress suites clean over 20 extra repeats per compiler;
  clang-format and clang-tidy clean. Logs in `results/phase-02/`.
- Measured (assistant, cloud container only): Experiment 1 grid and a reduced Experiment 2.
  With heavy per-event work the pipeline reached up to 3.4× the single-threaded baseline; with
  near-zero work it was 0.1–0.4× (slower). Details in the Phase 2 report §16–17.
- Owner committed and pushed `3539c5c`. On the owner's Mac (AppleClang 21) debug passed 114/114
  and release passed 115/115, including `bench.smoke`.
- Not run: macOS sanitizer presets, full Experiment 2, coverage, independent reproduction.
- CI run #3 on `3539c5c` passed (4m 59s).
- Waiting on: owner approval (criterion 2.15). Phase 3 not started.
- Report: `docs/phase-reports/phase-02.md`.

### 2026-11-25 — Phases 0 and 1 submitted for review
- Implemented: telemetry value model, validation contracts, freshness classification, deterministic
  synthetic generator, `faulttwin-synth` CLI, CMake presets, sanitizer builds, CI workflow, docs.
- Verified: 57/57 CTest tests pass for GCC 13.3 and Clang 18.1 in debug, release, asan-ubsan and
  tsan on Linux x86_64 (logs in `results/phase-01/`). clang-format and clang-tidy clean.
- Committed by the owner as root commit `3223488` (75 files). `ci.yml` not yet committed.
- Owner ran the macOS debug preset: AppleClang 21, 57/57 pass. Two warnings, both outside our own
  code: GoogleTest `-Wcharacter-conversion`, and an ld duplicate-library warning, now fixed
  (uncommitted).
- Owner committed and pushed `b36a903` (workflow, link fix, macOS log). CI run #1 on it passed: all
  10 jobs, 4m 45s (https://github.com/lavanesh-tech/faulttwin-ai/actions/runs/45714766090).
- Not verified: macOS release/sanitizer presets, line coverage.
- Waiting on: owner review and approval (criterion 1.17). Phase 2 not started.
- Report: `docs/phase-reports/phase-01.md`.
